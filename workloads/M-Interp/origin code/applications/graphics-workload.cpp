/**
 * @file graphics-workload.cpp
 * @brief BTF 数据集插值查询程序
 *
 * 功能描述：
 * 1. 使用 mmap 加载 BTF 数据集 (btf_data.btf)
 * 2. 从 EXR 文件读取查询 location 数组 (uv0.exr, w0.exr)
 * 3. 进行球面坐标和 UV 空间的插值
 * 4. 输出结果到 EXR 文件
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <random>
#include <vector>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <filesystem>
#include <omp.h>

// BTF 格式头文件
#include "btf_format.h"
#include "batch_load.h"

// TinyEXR - 需要先包含 zlib
#include <zlib.h>
#define TINYEXR_USE_MINIZ 0
#define TINYEXR_IMPLEMENTATION
#include "tinyexr.h"

// ============================================================================
// 配置参数
// ============================================================================

struct WorkloadConfig {
    // BTF 数据集路径
    std::string btf_file = "btf_data.btf";
    
    // 查询图像目录 (包含 uv<num>.exr 和 w<num>.exr)
    std::string input_dir = "BTFGTInput";
    
    // 输出目录
    std::string output_dir = "./output";
    
    // 处理的图片组数 (从 0 开始)
    int num_images = 10;
    
    // 起始图片编号
    int start_index = 0;
    
    // 线程数 (0 表示使用所有可用核心)
    int num_threads = 0;
    
    // 是否保存结果到文件
    bool save_result = true;
    
    // 获取 UV 图像路径
    std::string get_uv_path(int idx) const {
        return input_dir + "/uv" + std::to_string(idx) + ".exr";
    }
    
    // 获取 W 图像路径
    std::string get_w_path(int idx) const {
        return input_dir + "/w" + std::to_string(idx) + ".exr";
    }
    
    // 获取输出文件路径
    std::string get_output_path(int idx) const {
        return output_dir + "/result" + std::to_string(idx) + ".exr";
    }
    
    void print() const {
        int actual_threads = num_threads > 0 ? num_threads : omp_get_max_threads();
        std::cout << "========== 负载配置 ==========\n";
        std::cout << "BTF 数据集:   " << btf_file << "\n";
        std::cout << "输入目录:     " << input_dir << "\n";
        std::cout << "输出目录:     " << output_dir << "\n";
        std::cout << "起始编号:     " << start_index << "\n";
        std::cout << "处理组数:     " << num_images << "\n";
        std::cout << "图片编号范围: [" << start_index << ", " << (start_index + num_images - 1) << "]\n";
        std::cout << "插值方法:     UV 双线性 + 球面最近邻\n";
        std::cout << "线程数:       " << actual_threads << "\n";
        std::cout << "并行模式:     图片级并行\n";
        std::cout << "保存结果:     " << (save_result ? "是" : "否") << "\n";
        std::cout << "==============================\n\n";
    }
};

// ============================================================================
// EXR 文件读写工具
// ============================================================================

/**
 * @brief EXR 图像数据 (自定义结构，避免与 tinyexr 冲突)
 */
struct EXRImageData {
    std::vector<float> data;  // RGBA 或 RGB 数据，按像素交错排列
    int width = 0;
    int height = 0;
    int channels = 0;
    
    float* pixel(int x, int y) {
        return &data[(y * width + x) * channels];
    }
    
    const float* pixel(int x, int y) const {
        return &data[(y * width + x) * channels];
    }
    
    float get(int x, int y, int c) const {
        return data[(y * width + x) * channels + c];
    }
    
    void set(int x, int y, int c, float v) {
        data[(y * width + x) * channels + c] = v;
    }
};

/**
 * @brief 读取 EXR 文件
 */
bool load_exr(const std::string& filename, EXRImageData& img) {
    float* rgba = nullptr;
    int width, height;
    const char* err = nullptr;
    
    int ret = LoadEXR(&rgba, &width, &height, filename.c_str(), &err);
    
    if (ret != TINYEXR_SUCCESS) {
        if (err) {
            std::cerr << "EXR 加载错误 [" << filename << "]: " << err << std::endl;
            FreeEXRErrorMessage(err);
        }
        return false;
    }
    
    img.width = width;
    img.height = height;
    img.channels = 4;  // LoadEXR 总是返回 RGBA
    img.data.assign(rgba, rgba + width * height * 4);
    
    free(rgba);
    return true;
}

/**
 * @brief 保存 EXR 文件 (RGB)
 */
bool save_exr(const std::string& filename, const EXRImageData& img) {
    if (img.channels < 3) {
        std::cerr << "保存 EXR 需要至少 3 个通道" << std::endl;
        return false;
    }
    
    // 准备通道数据 (tinyexr 需要分离的通道)
    std::vector<float> images[3];
    for (int c = 0; c < 3; ++c) {
        images[c].resize(img.width * img.height);
        for (int y = 0; y < img.height; ++y) {
            for (int x = 0; x < img.width; ++x) {
                images[c][y * img.width + x] = img.get(x, y, c);
            }
        }
    }
    
    float* image_ptr[3] = { images[2].data(), images[1].data(), images[0].data() };  // BGR 顺序
    
    EXRHeader header;
    InitEXRHeader(&header);
    
    EXRImage exr_image;
    InitEXRImage(&exr_image);
    
    exr_image.num_channels = 3;
    exr_image.images = (unsigned char**)image_ptr;
    exr_image.width = img.width;
    exr_image.height = img.height;
    
    header.num_channels = 3;
    header.channels = (EXRChannelInfo*)malloc(sizeof(EXRChannelInfo) * 3);
    
    // 设置通道名称 (必须按字母顺序: B, G, R)
    strncpy(header.channels[0].name, "B", 255);
    strncpy(header.channels[1].name, "G", 255);
    strncpy(header.channels[2].name, "R", 255);
    
    header.pixel_types = (int*)malloc(sizeof(int) * 3);
    header.requested_pixel_types = (int*)malloc(sizeof(int) * 3);
    for (int i = 0; i < 3; ++i) {
        header.pixel_types[i] = TINYEXR_PIXELTYPE_FLOAT;
        header.requested_pixel_types[i] = TINYEXR_PIXELTYPE_HALF;  // 使用半精度存储
    }
    
    const char* err = nullptr;
    int ret = SaveEXRImageToFile(&exr_image, &header, filename.c_str(), &err);
    
    free(header.channels);
    free(header.pixel_types);
    free(header.requested_pixel_types);
    
    if (ret != TINYEXR_SUCCESS) {
        if (err) {
            std::cerr << "EXR 保存错误: " << err << std::endl;
            FreeEXRErrorMessage(err);
        }
        return false;
    }
    
    return true;
}

// ============================================================================
// Location 数据结构
// ============================================================================

/**
 * @brief 6 维位置信息
 * location = (u, v, theta_1, phi_1, theta_2, phi_2)
 * - u, v: BTF 纹理坐标
 * - theta_1, phi_1: 光源方向球面坐标
 * - theta_2, phi_2: 视角方向球面坐标
 */
struct Location6D {
    float u, v;              // 纹理坐标
    float theta_1, phi_1;    // 光源方向 (球面坐标)
    float theta_2, phi_2;    // 视角方向 (球面坐标)
    bool valid;              // 是否有效 (mask)
    
    Location6D() : u(0), v(0), theta_1(0), phi_1(0), theta_2(0), phi_2(0), valid(false) {}
};

// ============================================================================
// BTF 查询器
// ============================================================================

/**
 * @brief BTF 数据查询类
 */
class BTFQuery {
public:
    explicit BTFQuery(const std::string& btf_path)
        : btf_(btf_path.c_str()) {
        std::cout << "BTF 数据集加载完成:\n";
        std::cout << "  尺寸: " << btf_.width() << " x " << btf_.height() << "\n";
        std::cout << "  光源数: " << btf_.n_lights() << "\n";
        std::cout << "  视角数: " << btf_.n_views() << "\n";
        std::cout << "  通道数: " << btf_.n_channels() << "\n\n";
        
        // 提取球面坐标数据
        extract_spherical_coords();
    }
    
    uint32_t width() const { return btf_.width(); }
    uint32_t height() const { return btf_.height(); }
    uint32_t n_lights() const { return btf_.n_lights(); }
    uint32_t n_views() const { return btf_.n_views(); }
    
    static constexpr size_t kBatchSize = 64;  // locations per batch

    /**
     * @brief 批量查询 BTF 值（UV 双线性插值 + 球面坐标最近邻）
     */
    void query_batch(const Location6D* locations, size_t count, float* rgb_values) const {
        std::fill(rgb_values, rgb_values + count * 3, 0.0f);
        query_bilinear_batch(locations, count, rgb_values);
    }

private:
    /**
     * @brief 提取球面坐标数据
     */
    void extract_spherical_coords() {
        std::cout << "提取球面坐标数据...\n";
        
        // 提取光源球面坐标
        int n_l = btf_.n_lights();
        light_theta_.resize(n_l);
        light_phi_.resize(n_l);
        SphericalCoord* light_sph = btf_.light_spherical();
        for (int i = 0; i < n_l; ++i) {
            light_theta_[i] = light_sph[i].theta;
            light_phi_[i] = light_sph[i].phi;
        }
        
        // 提取视角球面坐标
        int n_v = btf_.n_views();
        view_theta_.resize(n_v);
        view_phi_.resize(n_v);
        SphericalCoord* view_sph = btf_.view_spherical();
        for (int i = 0; i < n_v; ++i) {
            view_theta_[i] = view_sph[i].theta;
            view_phi_[i] = view_sph[i].phi;
        }
    }
    
    
    /**
     * @brief 找到最近的球面坐标索引
     */
    int find_nearest_index(const std::vector<double>& theta, const std::vector<double>& phi,
                           double query_theta, double query_phi) const {
        int best_idx = 0;
        double best_dist = std::numeric_limits<double>::max();
        
        for (size_t i = 0; i < theta.size(); ++i) {
            double dtheta = theta[i] - query_theta * M_PI;
            double dphi = phi[i] - query_phi * M_PI * 2.0;
            
            // 处理 phi 的周期性 [0, 2*pi]
            while (dphi > M_PI) dphi -= 2 * M_PI;
            while (dphi < -M_PI) dphi += 2 * M_PI;
            
            double dist = dtheta * dtheta + dphi * dphi;
            
            if (dist < best_dist) {
                best_dist = dist;
                best_idx = i;
            }
        }
        
        return best_idx;
    }
    
    // The four texels around a location: (y0,x0), (y0,x1), (y1,x0), (y1,x1).
    // A texel is three adjacent channels.
    struct BilinearQuery {
        size_t location;
        const float* texel[4];
        float tx, ty;
    };

    /**
     * @brief 双线性插值查询 (UV 空间使用 BilinearInterpolator 概念)
     * 先算出一批位置的 texel 地址, 再统一读取, 最后插值
     */
    void query_bilinear_batch(const Location6D* locations, size_t count, float* rgb_values) const {
        std::array<BilinearQuery, kBatchSize> queries;
        std::array<const float*, 4 * kBatchSize> addresses;
        std::array<float, 4 * kBatchSize> first_channel;
        size_t query_count = 0;

        // 1. Find the texels of all locations.
        for (size_t i = 0; i < count; ++i) {
            const Location6D& loc = locations[i];
            if (!loc.valid) {
                continue;
            }

            // 找到最近的光源和视角索引
            int light_idx = find_nearest_index(light_theta_, light_phi_, loc.theta_1, loc.phi_1);
            int view_idx = find_nearest_index(view_theta_, view_phi_, loc.theta_2, loc.phi_2);

            // UV 双线性插值
            float fx = loc.u * (btf_.width() - 1);
            float fy = loc.v * (btf_.height() - 1);

            int x0 = static_cast<int>(std::floor(fx));
            int y0 = static_cast<int>(std::floor(fy));
            int x1 = x0 + 1;
            int y1 = y0 + 1;

            // 边界处理
            x0 = std::clamp(x0, 0, (int)btf_.width() - 1);
            x1 = std::clamp(x1, 0, (int)btf_.width() - 1);
            y0 = std::clamp(y0, 0, (int)btf_.height() - 1);
            y1 = std::clamp(y1, 0, (int)btf_.height() - 1);

            BilinearQuery& query = queries[query_count];
            query.location = i;
            query.tx = fx - std::floor(fx);
            query.ty = fy - std::floor(fy);
            query.texel[0] = btf_.ptr(y0, x0, light_idx, view_idx, 0);
            query.texel[1] = btf_.ptr(y0, x1, light_idx, view_idx, 0);
            query.texel[2] = btf_.ptr(y1, x0, light_idx, view_idx, 0);
            query.texel[3] = btf_.ptr(y1, x1, light_idx, view_idx, 0);
            std::copy_n(query.texel, 4, addresses.begin() + 4 * query_count);
            ++query_count;
        }

        // 2. Load the first channel of every texel.
        load_texels(addresses.data(), first_channel.data(), 4 * query_count);

        // 3. Interpolate. The other channels are next to the first one.
        for (size_t q = 0; q < query_count; ++q) {
            const BilinearQuery& query = queries[q];
            const float tx = query.tx, ty = query.ty;
            float* rgb = rgb_values + query.location * 3;
            for (int c = 0; c < 3; ++c) {
                float v[4];
                for (int corner = 0; corner < 4; ++corner) {
                    v[corner] = c == 0 ? first_channel[4 * q + corner] : query.texel[corner][c];
                }

                // 双线性插值公式 (与 BilinearInterpolator 相同)
                rgb[c] = (1 - ty) * ((1 - tx) * v[0] + tx * v[1]) +
                         ty * ((1 - tx) * v[2] + tx * v[3]);
            }
        }
    }

    BTFFile btf_;
    
    // 球面坐标数据
    std::vector<double> light_theta_;
    std::vector<double> light_phi_;
    std::vector<double> view_theta_;
    std::vector<double> view_phi_;
};

// ============================================================================
// 主负载执行器
// ============================================================================

class WorkloadExecutor {
public:
    WorkloadExecutor(const WorkloadConfig& config) : config_(config) {}
    
    /**
     * @brief 执行完整的负载流程
     */
    void run() {
        auto total_start = std::chrono::high_resolution_clock::now();
        
        // 设置 OpenMP 线程数
        int num_threads = config_.num_threads > 0 ? config_.num_threads : omp_get_max_threads();
        omp_set_num_threads(num_threads);
        
        // 0. 创建输出目录
        std::cout << "========== 创建输出目录 ==========\n";
        if (!std::filesystem::exists(config_.output_dir)) {
            std::filesystem::create_directories(config_.output_dir);
            std::cout << "创建目录: " << config_.output_dir << "\n";
        } else {
            std::cout << "输出目录已存在: " << config_.output_dir << "\n";
        }
        std::cout << "\n";
        
        // 1. 加载 BTF 数据集
        std::cout << "========== 加载 BTF 数据集 ==========\n";
        BTFQuery btf(config_.btf_file);
        
        // 统计信息 (使用原子操作保证线程安全)
        std::atomic<size_t> total_valid_pixels{0};
        std::atomic<int> processed_count{0};
        std::atomic<int> failed_count{0};
        std::mutex output_mutex;  // 用于保护控制台输出
        
        // 2. 批量处理每组图片
        std::cout << "========== 开始批量处理 (OpenMP) ==========\n";
        std::cout << "插值方法: UV 空间双线性插值 + 球面坐标最近邻\n";
        std::cout << "并行模式: 图片级并行, 线程数: " << num_threads << "\n\n";
        
        auto query_start = std::chrono::high_resolution_clock::now();
        
        run_image_parallel(btf, total_valid_pixels,
                           processed_count, failed_count, output_mutex);
        
        auto query_end = std::chrono::high_resolution_clock::now();
        double query_elapsed = std::chrono::duration<double>(query_end - query_start).count();
        
        auto total_end = std::chrono::high_resolution_clock::now();
        double total_elapsed = std::chrono::duration<double>(total_end - total_start).count();
        
        std::cout << "========== 批量处理完成 ==========\n";
        std::cout << "成功处理: " << processed_count.load() << " 组\n";
        std::cout << "处理失败: " << failed_count.load() << " 组\n";
        std::cout << "总有效像素: " << total_valid_pixels.load() << "\n";
        std::cout << "查询总耗时: " << std::fixed << std::setprecision(2) 
                  << query_elapsed << " 秒\n";
        if (query_elapsed > 0) {
            std::cout << "平均吞吐量: " << std::setprecision(0) 
                      << (total_valid_pixels.load() / query_elapsed) << " 有效像素/秒\n";
        }
        std::cout << "程序总耗时: " << std::setprecision(2) << total_elapsed << " 秒\n";
        std::cout << "输出目录: " << config_.output_dir << "\n";
        std::cout << "==================================\n";
    }

private:
    /**
     * @brief 图片级并行处理 (不同图片组并行处理)
     */
    void run_image_parallel(const BTFQuery& btf,
                           std::atomic<size_t>& total_valid_pixels,
                           std::atomic<int>& processed_count,
                           std::atomic<int>& failed_count,
                           std::mutex& output_mutex) {
        
        #pragma omp parallel for schedule(dynamic)
        for (int img_idx = config_.start_index; 
             img_idx < config_.start_index + config_.num_images; 
             ++img_idx) {
            
            std::string uv_path = config_.get_uv_path(img_idx);
            std::string w_path = config_.get_w_path(img_idx);
            std::string output_path = config_.get_output_path(img_idx);
            
            {
                std::lock_guard<std::mutex> lock(output_mutex);
                std::cout << "[线程 " << omp_get_thread_num() << "] 处理图片组 " << img_idx << "\n";
            }
            
            // 加载查询图像
            EXRImageData uv_img, w_img;
            
            if (!load_exr(uv_path, uv_img)) {
                std::lock_guard<std::mutex> lock(output_mutex);
                std::cerr << "  [跳过] 无法加载 UV 图像: " << uv_path << "\n";
                failed_count++;
                continue;
            }
            
            if (!load_exr(w_path, w_img)) {
                std::lock_guard<std::mutex> lock(output_mutex);
                std::cerr << "  [跳过] 无法加载 W 图像: " << w_path << "\n";
                failed_count++;
                continue;
            }
            
            // 验证尺寸匹配
            if (uv_img.width != w_img.width || uv_img.height != w_img.height) {
                std::lock_guard<std::mutex> lock(output_mutex);
                std::cerr << "  [跳过] UV 和 W 图像尺寸不匹配\n";
                failed_count++;
                continue;
            }
            
            int img_width = uv_img.width;
            int img_height = uv_img.height;
            
            // 构建 Location 数组
            std::vector<Location6D> locations(img_width * img_height);
            size_t valid_count = 0;
            
            for (int y = 0; y < img_height; ++y) {
                for (int x = 0; x < img_width; ++x) {
                    int idx = y * img_width + x;
                    Location6D& loc = locations[idx];
                    
                    loc.u = uv_img.get(x, y, 0);
                    loc.v = uv_img.get(x, y, 1);
                    float mask = uv_img.get(x, y, 2);
                    loc.valid = (mask > 0.5f);
                    
                    loc.theta_1 = w_img.get(x, y, 0);
                    loc.phi_1 = w_img.get(x, y, 1);
                    loc.theta_2 = w_img.get(x, y, 2);
                    loc.phi_2 = w_img.get(x, y, 3);
                    
                    if (loc.valid) valid_count++;
                }
            }
            
            // 执行插值查询
            auto query_start = std::chrono::high_resolution_clock::now();
            
            EXRImageData result;
            result.width = img_width;
            result.height = img_height;
            result.channels = 4;
            result.data.resize(img_width * img_height * 4, 0);
            
            std::array<float, BTFQuery::kBatchSize * 3> batch_rgb;
            for (size_t begin = 0; begin < locations.size(); begin += BTFQuery::kBatchSize) {
                size_t count = std::min(BTFQuery::kBatchSize, locations.size() - begin);
                btf.query_batch(locations.data() + begin, count, batch_rgb.data());

                for (size_t i = begin; i < begin + count; ++i) {
                    int x = i % img_width;
                    int y = i / img_width;
                    const float* rgb = batch_rgb.data() + (i - begin) * 3;

                    result.set(x, y, 0, rgb[0]);
                    result.set(x, y, 1, rgb[1]);
                    result.set(x, y, 2, rgb[2]);
                    result.set(x, y, 3, locations[i].valid ? 1.0f : 0.0f);
                }
            }
            
            auto query_end = std::chrono::high_resolution_clock::now();
            double query_elapsed = std::chrono::duration<double>(query_end - query_start).count();
            
            // 保存结果
            if (config_.save_result) {
                if (save_exr(output_path, result)) {
                    std::lock_guard<std::mutex> lock(output_mutex);
                    std::cout << "[线程 " << omp_get_thread_num() << "] 完成图片组 " << img_idx
                              << ": " << img_width << "x" << img_height 
                              << ", 有效像素: " << valid_count 
                              << ", 耗时: " << std::fixed << std::setprecision(3) << query_elapsed << "s"
                              << "\n  -> " << output_path << "\n";
                    
                    total_valid_pixels += valid_count;
                    processed_count++;
                } else {
                    std::lock_guard<std::mutex> lock(output_mutex);
                    std::cerr << "  [失败] 无法保存结果到: " << output_path << "\n";
                    failed_count++;
                }
            } else {
                total_valid_pixels += valid_count;
                processed_count++;
            }
        }
    }
    
private:
    WorkloadConfig config_;
};

// ============================================================================
// 配置解析
// ============================================================================

WorkloadConfig parse_config(int argc, char* argv[]) {
    WorkloadConfig config;
    
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        
        if (arg == "--help" || arg == "-h") {
            std::cout << "用法: " << argv[0] << " [选项]\n\n";
            std::cout << "选项:\n";
            std::cout << "  --btf FILE           BTF 数据集文件路径\n";
            std::cout << "                       (默认: btf_data.btf)\n";
            std::cout << "  --input DIR          输入图像目录 (包含 uv<N>.exr 和 w<N>.exr)\n";
            std::cout << "                       (默认: BTFGTInput)\n";
            std::cout << "  --output DIR         输出目录 (结果保存为 result<N>.exr)\n";
            std::cout << "                       (默认: ./output)\n";
            std::cout << "  --num N              处理的图片组数\n";
            std::cout << "                       (默认: 10)\n";
            std::cout << "  --start N            起始图片编号\n";
            std::cout << "                       (默认: 0)\n";
            std::cout << "  --threads N          线程数 (0 表示使用所有可用核心)\n";
            std::cout << "                       (默认: 0)\n";
            std::cout << "  --no-save            不保存结果到文件 (仅执行查询)\n";
            std::cout << "  --help, -h           显示帮助信息\n\n";
            std::cout << "输入文件格式:\n";
            std::cout << "  UV 图像 (uv<N>.exr):\n";
            std::cout << "    - R: u 纹理坐标\n";
            std::cout << "    - G: v 纹理坐标\n";
            std::cout << "    - B: mask (>0.5 表示有效像素)\n\n";
            std::cout << "  W 图像 (w<N>.exr):\n";
            std::cout << "    - R: theta_1 (光源方向极角)\n";
            std::cout << "    - G: phi_1 (光源方向方位角)\n";
            std::cout << "    - B: theta_2 (视角方向极角)\n";
            std::cout << "    - A: phi_2 (视角方向方位角)\n\n";
            std::cout << "输出文件格式:\n";
            std::cout << "  result<N>.exr:\n";
            std::cout << "    - R, G, B: BTF 查询结果颜色值\n";
            std::cout << "    - A: mask\n\n";
            std::cout << "示例:\n";
            std::cout << "  " << argv[0] << " --num 100 --start 0 --output ./results\n";
            std::cout << "  处理图片 uv0.exr~uv99.exr, w0.exr~w99.exr，输出到 ./results/\n";
            exit(0);
        }
        
        if (arg == "--btf" && i + 1 < argc) {
            config.btf_file = argv[++i];
        } else if (arg == "--input" && i + 1 < argc) {
            config.input_dir = argv[++i];
        } else if (arg == "--output" && i + 1 < argc) {
            config.output_dir = argv[++i];
        } else if (arg == "--num" && i + 1 < argc) {
            config.num_images = std::stoi(argv[++i]);
        } else if (arg == "--start" && i + 1 < argc) {
            config.start_index = std::stoi(argv[++i]);
        } else if (arg == "--threads" && i + 1 < argc) {
            config.num_threads = std::stoi(argv[++i]);
        } else if (arg == "--no-save") {
            config.save_result = false;
        }
    }
    
    return config;
}

// ============================================================================
// 主函数
// ============================================================================

int main(int argc, char* argv[]) {
    std::cout << "================================================\n";
    std::cout << "   BTF 批量插值查询程序\n";
    std::cout << "================================================\n\n";
    
    try {
        // 解析配置
        WorkloadConfig config = parse_config(argc, argv);
        config.print();
        
        // 创建并执行负载
        WorkloadExecutor executor(config);
        executor.run();
        
    } catch (const std::exception& e) {
        std::cerr << "错误: " << e.what() << std::endl;
        return 1;
    }
    
    return 0;
}
