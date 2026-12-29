/**
 * BTF 文件格式 C/C++ 头文件
 * 
 * 用于读取 merge_btf.py 生成的 .btf 文件
 * 
 * 使用示例:
 *     #include "btf_format.h"
 *     #include <sys/mman.h>
 *     #include <fcntl.h>
 *     #include <sys/stat.h>
 *     
 *     int fd = open("btf_data.btf", O_RDONLY);
 *     struct stat sb;
 *     fstat(fd, &sb);
 *     
 *     void* mapped = mmap(nullptr, sb.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
 *     BTFHeader* header = (BTFHeader*)mapped;
 *     
 *     // 验证文件
 *     if (!btf_validate_header(header)) {
 *         // 错误处理
 *     }
 *     
 *     // 获取数据指针
 *     float* btf_data = (float*)((char*)mapped + header->btf_offset);
 *     double* light_sph = (double*)((char*)mapped + header->light_sph_offset);
 *     
 *     // 访问像素 (y, x) 在光源 l、视角 v 下的 RGB
 *     size_t idx = btf_index(header, y, x, l, v, 0);  // channel 0 = R
 *     float r = btf_data[idx];
 */

#ifndef BTF_FORMAT_H
#define BTF_FORMAT_H

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 文件格式常量 */
#define BTF_MAGIC "BTF"
#define BTF_VERSION 1
#define BTF_HEADER_SIZE 4096
#define BTF_DTYPE_FLOAT32 0
#define BTF_DTYPE_FLOAT64 1

/* BTF 文件头部结构 (紧凑排列) */
#pragma pack(push, 1)
typedef struct {
    char     magic[4];           /* "BTF\0" */
    uint32_t version;            /* 版本号 (1) */
    uint32_t height;             /* 图像高度 */
    uint32_t width;              /* 图像宽度 */
    uint32_t n_lights;           /* 光源数量 */
    uint32_t n_views;            /* 视角数量 */
    uint32_t n_channels;         /* 通道数 (3 for RGB) */
    uint32_t btf_dtype;          /* 数据类型: 0=float32, 1=float64 */
    
    uint64_t btf_offset;         /* BTF 主数据偏移 */
    uint64_t btf_size;           /* BTF 主数据大小 (bytes) */
    
    uint64_t light_sph_offset;   /* 光源球面坐标偏移 */
    uint64_t light_sph_size;     /* 光源球面坐标大小 */
    
    uint64_t view_sph_offset;    /* 视角球面坐标偏移 */
    uint64_t view_sph_size;      /* 视角球面坐标大小 */
    
    uint64_t light_cart_offset;  /* 光源笛卡尔坐标偏移 */
    uint64_t light_cart_size;    /* 光源笛卡尔坐标大小 */
    
    uint64_t view_cart_offset;   /* 视角笛卡尔坐标偏移 */
    uint64_t view_cart_size;     /* 视角笛卡尔坐标大小 */
    
    char     reserved[3984];     /* 保留字段 (填充到 4096 bytes) */
} BTFHeader;
#pragma pack(pop)

/* 球面坐标结构 (theta, phi) */
typedef struct {
    double theta;  /* 极角 [0, pi], 与 +z 轴的夹角 */
    double phi;    /* 方位角 [0, 2*pi], 从 +x 轴在 xy 平面上 */
} SphericalCoord;

/* 笛卡尔坐标结构 (x, y, z) */
typedef struct {
    double x, y, z;
} CartesianCoord;


/**
 * 验证 BTF 文件头部
 */
static inline bool btf_validate_header(const BTFHeader* header) {
    return (memcmp(header->magic, BTF_MAGIC, 3) == 0 &&
            header->version == BTF_VERSION);
}

/**
 * 计算 BTF 数据的线性索引
 * 
 * 数组布局: btf_data[height][width][n_lights][n_views][n_channels]
 * 
 * @param header BTF 文件头部
 * @param y      像素 y 坐标 (行)
 * @param x      像素 x 坐标 (列)
 * @param l      光源索引
 * @param v      视角索引
 * @param c      通道索引 (0=R, 1=G, 2=B)
 * @return       线性索引
 */
static inline size_t btf_index(const BTFHeader* header,
                                size_t y, size_t x, 
                                size_t l, size_t v, size_t c) {
    return ((((y * header->width + x) * header->n_lights + l) * 
             header->n_views + v) * header->n_channels + c);
}

/**
 * 计算步长 (strides)
 * 用于从某个维度快速跳转
 */
static inline void btf_get_strides(const BTFHeader* header,
                                    size_t* stride_y,
                                    size_t* stride_x,
                                    size_t* stride_l,
                                    size_t* stride_v) {
    *stride_v = header->n_channels;
    *stride_l = header->n_views * (*stride_v);
    *stride_x = header->n_lights * (*stride_l);
    *stride_y = header->width * (*stride_x);
}

/**
 * 获取光源球面坐标指针
 * @return 指向 SphericalCoord[n_lights] 数组的指针
 */
static inline SphericalCoord* btf_get_light_spherical(void* mapped, const BTFHeader* header) {
    return (SphericalCoord*)((char*)mapped + header->light_sph_offset);
}

/**
 * 获取视角球面坐标指针
 * @return 指向 SphericalCoord[n_views] 数组的指针
 */
static inline SphericalCoord* btf_get_view_spherical(void* mapped, const BTFHeader* header) {
    return (SphericalCoord*)((char*)mapped + header->view_sph_offset);
}

/**
 * 获取光源笛卡尔坐标指针
 * @return 指向 CartesianCoord[n_lights] 数组的指针
 */
static inline CartesianCoord* btf_get_light_cartesian(void* mapped, const BTFHeader* header) {
    return (CartesianCoord*)((char*)mapped + header->light_cart_offset);
}

/**
 * 获取视角笛卡尔坐标指针
 * @return 指向 CartesianCoord[n_views] 数组的指针
 */
static inline CartesianCoord* btf_get_view_cartesian(void* mapped, const BTFHeader* header) {
    return (CartesianCoord*)((char*)mapped + header->view_cart_offset);
}

/**
 * 获取 BTF 数据指针 (float32)
 */
static inline float* btf_get_data_f32(void* mapped, const BTFHeader* header) {
    return (float*)((char*)mapped + header->btf_offset);
}

/**
 * 获取 BTF 数据指针 (float64)
 */
static inline double* btf_get_data_f64(void* mapped, const BTFHeader* header) {
    return (double*)((char*)mapped + header->btf_offset);
}

#ifdef __cplusplus
}

/* C++ 便捷封装 */
#include <stdexcept>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

class BTFFile {
public:
    BTFFile(const char* filepath) : fd_(-1), mapped_(nullptr), file_size_(0) {
        fd_ = open(filepath, O_RDONLY);
        if (fd_ < 0) {
            throw std::runtime_error("Failed to open BTF file");
        }
        
        struct stat sb;
        if (fstat(fd_, &sb) < 0) {
            close(fd_);
            throw std::runtime_error("Failed to stat BTF file");
        }
        file_size_ = sb.st_size;
        
        mapped_ = mmap(nullptr, file_size_, PROT_READ, MAP_SHARED, fd_, 0);
        if (mapped_ == MAP_FAILED) {
            close(fd_);
            throw std::runtime_error("Failed to mmap BTF file");
        }
        
        // 设置随机访问模式，禁用预读取
        madvise(mapped_, file_size_, MADV_RANDOM);
        
        header_ = (BTFHeader*)mapped_;
        if (!btf_validate_header(header_)) {
            munmap(mapped_, file_size_);
            close(fd_);
            throw std::runtime_error("Invalid BTF file");
        }
        
        btf_get_strides(header_, &stride_y_, &stride_x_, &stride_l_, &stride_v_);
    }
    
    ~BTFFile() {
        if (mapped_ && mapped_ != MAP_FAILED) {
            munmap(mapped_, file_size_);
        }
        if (fd_ >= 0) {
            close(fd_);
        }
    }
    
    /* 禁止拷贝 */
    BTFFile(const BTFFile&) = delete;
    BTFFile& operator=(const BTFFile&) = delete;
    
    /* 获取维度信息 */
    uint32_t height() const { return header_->height; }
    uint32_t width() const { return header_->width; }
    uint32_t n_lights() const { return header_->n_lights; }
    uint32_t n_views() const { return header_->n_views; }
    uint32_t n_channels() const { return header_->n_channels; }
    
    /* 获取数据指针 */
    float* data() const { return btf_get_data_f32(mapped_, header_); }
    
    /* 访问像素值 (y, x, light, view, channel) */
    float operator()(size_t y, size_t x, size_t l, size_t v, size_t c) const {
        return data()[y * stride_y_ + x * stride_x_ + l * stride_l_ + v * stride_v_ + c];
    }
    
    /* 获取像素值指针 (y, x, light, view, channel) */
    float* ptr(size_t y, size_t x, size_t l, size_t v, size_t c) const {
        return &data()[y * stride_y_ + x * stride_x_ + l * stride_l_ + v * stride_v_ + c];
    }
    
    /* 获取坐标数组 */
    SphericalCoord* light_spherical() const { return btf_get_light_spherical(mapped_, header_); }
    SphericalCoord* view_spherical() const { return btf_get_view_spherical(mapped_, header_); }
    CartesianCoord* light_cartesian() const { return btf_get_light_cartesian(mapped_, header_); }
    CartesianCoord* view_cartesian() const { return btf_get_view_cartesian(mapped_, header_); }
    
private:
    int fd_;
    void* mapped_;
    size_t file_size_;
    BTFHeader* header_;
    size_t stride_y_, stride_x_, stride_l_, stride_v_;
};

#endif /* __cplusplus */

#endif /* BTF_FORMAT_H */

