/*
 * The MIT License (MIT)
 *
 * Copyright (c) 2019 Ke Yang, Tsinghua University 
 * 
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */

#pragma once

#include <string>
#include <vector>
#include <iostream>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <type_traits>
#include <thread>
#include <random>
#include <functional>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <limits.h>

#include <omp.h>

#include "type.hpp"
#include "util.hpp"
#include "constants.hpp"
#include "storage.hpp"
#include "mpi_helper.hpp"

// Graph cache file magic number and version
#define GRAPH_CACHE_MAGIC 0x4B4B475241504800ULL  // "KKGRAPH\0"
#define GRAPH_CACHE_VERSION 1

// Graph cache file header structure
struct GraphCacheHeader
{
    uint64_t magic;           // Magic number for validation
    uint32_t version;         // File format version
    uint32_t edge_unit_size;  // sizeof(AdjUnit<edge_data_t>)
    uint32_t v_num;           // Total vertex number
    uint32_t padding1;        // Padding for alignment
    uint64_t e_num;           // Total edge number
    uint64_t local_e_num;     // Local edge number
    uint8_t partition_id;     // Local partition id
    uint8_t partition_num;    // Total partition number
    uint16_t padding2;        // Padding for alignment
    uint32_t padding3;        // Padding for alignment
    uint64_t adj_units_offset; // Offset of adj_units in the file (page aligned)
};

template<typename edge_data_t>
struct AdjUnit
{
    vertex_id_t neighbour;
    edge_data_t data;
};

template<>
struct AdjUnit<EmptyData>
{
    union
    {
        vertex_id_t neighbour;
        EmptyData data;
    };
};

template<typename edge_data_t>
struct AdjList
{
    AdjUnit<edge_data_t> *begin;
    AdjUnit<edge_data_t> *end;
    void init()
    {
        begin = nullptr;
        end = nullptr;
    }
};

//comprised column row
template<typename edge_data_t>
struct EdgeContainer
{
    AdjList<edge_data_t> *adj_lists;
    AdjUnit<edge_data_t> *adj_units;
    bool mmap_mode;           // Whether adj_units is mmap'd from file
    void *mmap_base;          // Base address of mmap'd region
    size_t mmap_size;         // Size of mmap'd region
    int mmap_fd;              // File descriptor for mmap

    EdgeContainer() : adj_lists(nullptr), adj_units(nullptr), 
                      mmap_mode(false), mmap_base(nullptr), mmap_size(0), mmap_fd(-1) {}
    ~EdgeContainer()
    {
        if (adj_lists != nullptr)
        {
            delete []adj_lists;
        }
        if (mmap_mode)
        {
            if (mmap_base != nullptr && mmap_base != MAP_FAILED)
            {
                munmap(mmap_base, mmap_size);
            }
            if (mmap_fd >= 0)
            {
                close(mmap_fd);
            }
        }
        else if (adj_units != nullptr)
        {
            delete []adj_units;
        }
    }
};

enum MPIMessageTag {
    Tag_ShuffleGraph,
    Tag_Msg
};

template<typename T>
class Message
{
public:
    vertex_id_t dst_vertex_id;
    T data;
};

struct DistributedExecutionCtx
{
    std::mutex phase_locks[DISTRIBUTEDEXECUTIONCTX_PHASENUM];
    int unlocked_phase;
    size_t **progress;
public:
    DistributedExecutionCtx()
    {
        progress = nullptr;
    }
};

enum GraphFormat
{
    GF_Binary,
    GF_Edgelist
};

template<typename edge_data_t>
class GraphEngine
{
protected: 
    vertex_id_t v_num;
    edge_id_t e_num;
    int worker_num;
    edge_id_t local_e_num;

    vertex_id_t *vertex_partition_begin;
    vertex_id_t *vertex_partition_end;

    partition_id_t local_partition_id;
    partition_id_t partition_num;

    MessageBuffer **thread_local_msg_buffer; 
    MessageBuffer **msg_send_buffer;
    MessageBuffer **msg_recv_buffer;
    std::mutex *send_locks;
    std::mutex *recv_locks;

    DistributedExecutionCtx dist_exec_ctx;
public:
    vertex_id_t *vertex_in_degree;
    vertex_id_t *vertex_out_degree;
    partition_id_t *vertex_partition_id;

    EdgeContainer<edge_data_t> *csr;

protected:
    void set_graph_engine_concurrency(int worker_num_param)
    {
        this->worker_num = worker_num_param;
        omp_set_dynamic(0);
        omp_set_num_threads(worker_num);
        //message buffer depends on worker number
        free_msg_buffer();
    }

public:
    inline bool is_local_vertex(vertex_id_t v_id)
    {
        return v_id >= vertex_partition_begin[local_partition_id]
            && v_id < vertex_partition_end[local_partition_id];
    }
    inline bool is_valid_edge(Edge<edge_data_t> e)
    {
        return e.src < v_num && e.dst < v_num;
    }
    inline vertex_id_t get_vertex_num()
    {
        return v_num;
    }
    inline edge_id_t get_edge_num()
    {
        return e_num;
    }
    inline int get_worker_num()
    {
        return worker_num;
    }
    inline vertex_id_t get_local_vertex_begin()
    {
        return vertex_partition_begin[local_partition_id];
    }
    inline vertex_id_t get_local_vertex_end()
    {
        return vertex_partition_end[local_partition_id];
    }
    inline vertex_id_t get_vertex_begin(partition_id_t p)
    {
        return vertex_partition_begin[p];
    }
    inline vertex_id_t get_vertex_end(partition_id_t p)
    {
        return vertex_partition_end[p];
    }

public:
    // deallocate a vertex array
    template<typename T>
    void dealloc_vertex_array(T * array)
    {
        dealloc_array(array, v_num);
    }

    template<typename T>
    void dealloc_array(T * array, size_t num)
    {
        munmap(array, sizeof(T) * num);
    }

    // allocate a vertex array
    template<typename T>
    T * alloc_vertex_array()
    {
        return alloc_array<T>(v_num);
    }

    template<typename T>
    T * alloc_array(size_t num)
    {
        T* array = (T*) mmap(NULL, sizeof(T) * num, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        assert(array != nullptr);
        return array;
    }

    GraphEngine()
    {
        vertex_partition_begin = nullptr;
        vertex_partition_end = nullptr;

        thread_local_msg_buffer = nullptr;
        msg_send_buffer = nullptr;
        msg_recv_buffer = nullptr;

        send_locks = nullptr;
        recv_locks = nullptr;

        vertex_in_degree = nullptr;
        vertex_out_degree = nullptr;
        vertex_partition_id = nullptr;

        csr = nullptr;

        this->worker_num = std::max(1, ((int)std::thread::hardware_concurrency()) - 1);
        omp_set_dynamic(0);
        omp_set_num_threads(worker_num);
    }

    virtual ~GraphEngine()
    {
        if (vertex_partition_begin != nullptr)
        {
            delete []vertex_partition_begin;
        }
        if (vertex_partition_end != nullptr)
        {
            delete []vertex_partition_end;
        }

        if (send_locks != nullptr)
        {
            delete []send_locks;
        }
        if (recv_locks != nullptr)
        {
            delete []recv_locks;
        }

        if (vertex_in_degree != nullptr)
        {
            dealloc_vertex_array<vertex_id_t>(vertex_in_degree);
        }
        if (vertex_out_degree != nullptr)
        {
            dealloc_vertex_array<vertex_id_t>(vertex_out_degree);
        }
        if (vertex_partition_id != nullptr)
        {
            dealloc_vertex_array<partition_id_t>(vertex_partition_id);
        }

        if (csr != nullptr)
        {
            delete csr;
        }

        if (dist_exec_ctx.progress != nullptr)
        {
            for (partition_id_t t_i = 0; t_i < worker_num; t_i++)
            {
                delete []dist_exec_ctx.progress[t_i];
            }
            delete []dist_exec_ctx.progress;
        }

        free_msg_buffer();
    }

    void build_edge_container(Edge<edge_data_t> *edges, edge_id_t local_edge_num, EdgeContainer<edge_data_t> *ec, vertex_id_t* vertex_out_degree)
    {
        ec->adj_lists = new AdjList<edge_data_t>[v_num];
        ec->adj_units = new AdjUnit<edge_data_t>[local_edge_num];
        edge_id_t chunk_edge_idx = 0;
        for (vertex_id_t v_i = vertex_partition_begin[local_partition_id]; v_i < vertex_partition_end[local_partition_id]; v_i++)
        {
            ec->adj_lists[v_i].begin = ec->adj_units + chunk_edge_idx;
            ec->adj_lists[v_i].end = ec->adj_lists[v_i].begin;
            chunk_edge_idx += vertex_out_degree[v_i];
        }
        for (edge_id_t e_i = 0; e_i < local_edge_num; e_i++)
        {
            auto e = edges[e_i];
            auto ep = ec->adj_lists[e.src].end ++;
            ep->neighbour = e.dst;
            if (!std::is_same<edge_data_t, EmptyData>::value)
            {
                ep->data = e.data;
            }
        }
    }

    void shuffle_edges(Edge<edge_data_t> *misc_edges, edge_id_t misc_e_num, Edge<edge_data_t> *local_edges, edge_id_t local_e_num)
    {
        // 单分区优化：直接复制数据，跳过 MPI 通信
        if (partition_num == 1)
        {
            assert(misc_e_num == local_e_num);
            std::copy(misc_edges, misc_edges + misc_e_num, local_edges);
            return;
        }

        std::vector<edge_id_t> e_count(partition_num, 0);
        for (edge_id_t e_i = 0; e_i < misc_e_num; e_i++)
        {
            e_count[vertex_partition_id[misc_edges[e_i].src]]++;
        }
        Edge<edge_data_t> *tmp_es  = new Edge<edge_data_t>[misc_e_num];
        std::vector<edge_id_t> e_p(partition_num, 0);
        for (partition_id_t p_i = 1; p_i < partition_num; p_i++)
        {
            e_p[p_i] = e_p[p_i - 1] + e_count[p_i - 1];
        }
        auto e_begin = e_p;
        for (edge_id_t e_i = 0; e_i < misc_e_num; e_i++)
        {
            auto pt = vertex_partition_id[misc_edges[e_i].src];
            tmp_es[e_p[pt] ++] = misc_edges[e_i];
        }
        edge_id_t local_edge_p = 0;
        std::thread send_thread([&](){
            for (partition_id_t step = 0; step < partition_num; step++)
            {
                partition_id_t dst = (local_partition_id + step) % partition_num;
                size_t tot_send_sz = e_count[dst] * sizeof(Edge<edge_data_t>);
#ifdef UNIT_TEST
                const int max_single_send_sz = (1 << 8) / sizeof(Edge<edge_data_t>) * sizeof(Edge<edge_data_t>);
#else
                const int max_single_send_sz = (1 << 28) / sizeof(Edge<edge_data_t>) * sizeof(Edge<edge_data_t>);
#endif
                void* send_data = tmp_es + e_begin[dst];
                while (true)
                {
                    MPI_Send(&tot_send_sz, 1, get_mpi_data_type<size_t>(), dst, Tag_ShuffleGraph, MPI_COMM_WORLD);
                    if (tot_send_sz == 0)
                    {
                        break;
                    }
                    int send_sz = std::min((size_t)max_single_send_sz, tot_send_sz);
                    tot_send_sz -= send_sz;
                    MPI_Send(send_data, send_sz, get_mpi_data_type<char>(), dst, Tag_ShuffleGraph, MPI_COMM_WORLD);
                    send_data = (char*)send_data + send_sz;
                }
                usleep(100000);
            }
        });
        std::thread recv_thread([&](){
            for (partition_id_t step = 0; step < partition_num; step++)
            {
                partition_id_t src = (local_partition_id + partition_num - step) % partition_num;
                while (true)
                {
                    size_t remained_sz;
                    MPI_Recv(&remained_sz, 1, get_mpi_data_type<size_t>(), src, Tag_ShuffleGraph, MPI_COMM_WORLD, MPI_STATUS_IGNORE);
                    if (remained_sz == 0)
                    {
                        break;
                    }

                    MPI_Status recv_status;
                    MPI_Probe(src, Tag_ShuffleGraph, MPI_COMM_WORLD, &recv_status);
                    int sz;
                    MPI_Get_count(&recv_status, get_mpi_data_type<char>(), &sz);

                    MPI_Recv(local_edges + local_edge_p, sz, get_mpi_data_type<char>(), src, Tag_ShuffleGraph, MPI_COMM_WORLD, MPI_STATUS_IGNORE);
                    local_edge_p += sz / sizeof(Edge<edge_data_t>);
                }
                usleep(100000);
            }
        });
        send_thread.join();
        recv_thread.join();
        delete []tmp_es;
        assert(local_e_num == local_edge_p);
    }

    // Generate cache file path for this partition
    std::string get_cache_file_path(const std::string& cache_path_prefix)
    {
        return cache_path_prefix + "." + std::to_string(local_partition_id);
    }

    // Check if cache file exists and is valid
    bool cache_file_exists(const std::string& cache_path)
    {
        struct stat st;
        if (stat(cache_path.c_str(), &st) != 0)
        {
            return false;
        }
        // Check if file is large enough to contain at least the header
        return st.st_size >= sizeof(GraphCacheHeader);
    }

    // Helper function to format bytes in human-readable format
    static std::string format_bytes(size_t bytes)
    {
        const char* units[] = {"B", "KB", "MB", "GB", "TB"};
        int unit_idx = 0;
        double size = static_cast<double>(bytes);
        while (size >= 1024.0 && unit_idx < 4)
        {
            size /= 1024.0;
            unit_idx++;
        }
        char buf[64];
        snprintf(buf, sizeof(buf), "%.2f %s", size, units[unit_idx]);
        return std::string(buf);
    }

    // Save graph to cache file
    void save_graph_to_cache(const std::string& cache_path_prefix)
    {
        Timer timer;
        std::string cache_path = get_cache_file_path(cache_path_prefix);

        FILE* f = fopen(cache_path.c_str(), "wb");
        if (f == nullptr)
        {
            fprintf(stderr, "Error: Cannot create cache file %s\n", cache_path.c_str());
            return;
        }

        // Calculate sizes for each section
        size_t header_size = sizeof(GraphCacheHeader);
        size_t partition_arrays_size = sizeof(vertex_id_t) * partition_num * 2;
        size_t vertex_out_degree_size = sizeof(vertex_id_t) * v_num;
        size_t vertex_in_degree_size = sizeof(vertex_id_t) * v_num;
        size_t vertex_partition_id_size = sizeof(partition_id_t) * v_num;
        size_t adj_units_size = sizeof(AdjUnit<edge_data_t>) * local_e_num;

        // Calculate page-aligned offset for adj_units
        size_t page_size = sysconf(_SC_PAGESIZE);
        size_t header_and_arrays_size = header_size + partition_arrays_size 
            + vertex_out_degree_size + vertex_in_degree_size + vertex_partition_id_size;
        
        size_t adj_units_offset = ((header_and_arrays_size + page_size - 1) / page_size) * page_size;
        size_t padding_size = adj_units_offset - header_and_arrays_size;
        size_t total_file_size = adj_units_offset + adj_units_size;

        // Print cache save statistics
        printf("=== Partition %d: Saving graph cache ===\n", local_partition_id);
        printf("  Cache file: %s\n", cache_path.c_str());
        printf("  Header:                    %s (%zu bytes)\n", format_bytes(header_size).c_str(), header_size);
        printf("  Partition arrays:          %s (%zu bytes, %d partitions)\n", 
               format_bytes(partition_arrays_size).c_str(), partition_arrays_size, partition_num);
        printf("  Vertex out-degree array:   %s (%zu bytes, %u vertices)\n", 
               format_bytes(vertex_out_degree_size).c_str(), vertex_out_degree_size, v_num);
        printf("  Vertex in-degree array:    %s (%zu bytes, %u vertices)\n", 
               format_bytes(vertex_in_degree_size).c_str(), vertex_in_degree_size, v_num);
        printf("  Vertex partition-id array: %s (%zu bytes, %u vertices)\n", 
               format_bytes(vertex_partition_id_size).c_str(), vertex_partition_id_size, v_num);
        printf("  Padding (page alignment):  %s (%zu bytes)\n", format_bytes(padding_size).c_str(), padding_size);
        printf("  Adj units (edge data):     %s (%zu bytes, %lu edges, %zu bytes/edge)\n", 
               format_bytes(adj_units_size).c_str(), adj_units_size, local_e_num, sizeof(AdjUnit<edge_data_t>));
        printf("  ----------------------------------------\n");
        printf("  Total file size:           %s (%zu bytes)\n", format_bytes(total_file_size).c_str(), total_file_size);

        // Prepare and write header
        GraphCacheHeader header;
        header.magic = GRAPH_CACHE_MAGIC;
        header.version = GRAPH_CACHE_VERSION;
        header.edge_unit_size = sizeof(AdjUnit<edge_data_t>);
        header.v_num = v_num;
        header.padding1 = 0;
        header.e_num = e_num;
        header.local_e_num = local_e_num;
        header.partition_id = local_partition_id;
        header.partition_num = partition_num;
        header.padding2 = 0;
        header.padding3 = 0;
        header.adj_units_offset = adj_units_offset;

        fwrite(&header, sizeof(GraphCacheHeader), 1, f);

        // Write partition info
        fwrite(vertex_partition_begin, sizeof(vertex_id_t), partition_num, f);
        fwrite(vertex_partition_end, sizeof(vertex_id_t), partition_num, f);

        // Write vertex arrays
        fwrite(vertex_out_degree, sizeof(vertex_id_t), v_num, f);
        fwrite(vertex_in_degree, sizeof(vertex_id_t), v_num, f);
        fwrite(vertex_partition_id, sizeof(partition_id_t), v_num, f);

        // Pad to page boundary
        size_t current_pos = ftell(f);
        if (current_pos < adj_units_offset)
        {
            size_t pad_size = adj_units_offset - current_pos;
            char* padding = new char[pad_size]();
            fwrite(padding, 1, pad_size, f);
            delete[] padding;
        }

        // Write adj_units
        fwrite(csr->adj_units, sizeof(AdjUnit<edge_data_t>), local_e_num, f);

        fclose(f);

        printf("Partition %d: saved graph cache in %.3lfs\n", local_partition_id, timer.duration());
    }

    // Load graph from cache file using mmap for adj_units
    bool load_graph_from_cache(const std::string& cache_path_prefix)
    {
        Timer timer;
        std::string cache_path = get_cache_file_path(cache_path_prefix);

        if (!cache_file_exists(cache_path))
        {
            printf("Partition %d: Cache file not found\n", local_partition_id);
            return false;
        }

        int fd = open(cache_path.c_str(), O_RDONLY);
        if (fd < 0)
        {
            fprintf(stderr, "Error: Cannot open cache file %s\n", cache_path.c_str());
            return false;
        }

        // Get file size first
        struct stat st;
        if (fstat(fd, &st) != 0)
        {
            fprintf(stderr, "Error: Cannot stat cache file %s\n", cache_path.c_str());
            close(fd);
            return false;
        }
        size_t file_size = st.st_size;

        // mmap the entire file for reading
        void* file_mmap_base = mmap(nullptr, file_size, PROT_READ, MAP_SHARED, fd, 0);
        if (file_mmap_base == MAP_FAILED)
        {
            fprintf(stderr, "Error: mmap failed for cache file\n");
            close(fd);
            return false;
        }

        // Read and validate header from mmap
        const char* mmap_ptr = static_cast<const char*>(file_mmap_base);
        const GraphCacheHeader* header = reinterpret_cast<const GraphCacheHeader*>(mmap_ptr);

        if (header->magic != GRAPH_CACHE_MAGIC)
        {
            fprintf(stderr, "Error: Invalid cache file magic number\n");
            munmap(file_mmap_base, file_size);
            close(fd);
            return false;
        }

        if (header->version != GRAPH_CACHE_VERSION)
        {
            fprintf(stderr, "Error: Cache file version mismatch\n");
            munmap(file_mmap_base, file_size);
            close(fd);
            return false;
        }

        if (header->edge_unit_size != sizeof(AdjUnit<edge_data_t>))
        {
            fprintf(stderr, "Error: Edge data type mismatch\n");
            munmap(file_mmap_base, file_size);
            close(fd);
            return false;
        }

        if (header->partition_id != local_partition_id || header->partition_num != partition_num)
        {
            fprintf(stderr, "Error: Partition configuration mismatch\n");
            munmap(file_mmap_base, file_size);
            close(fd);
            return false;
        }

        // Read graph metadata from header
        this->v_num = header->v_num;
        this->e_num = header->e_num;
        this->local_e_num = header->local_e_num;

        // Read partition arrays from mmap
        const char* data_ptr = mmap_ptr + sizeof(GraphCacheHeader);
        
        vertex_partition_begin = new vertex_id_t[partition_num];
        vertex_partition_end = new vertex_id_t[partition_num];
        memcpy(vertex_partition_begin, data_ptr, sizeof(vertex_id_t) * partition_num);
        data_ptr += sizeof(vertex_id_t) * partition_num;
        memcpy(vertex_partition_end, data_ptr, sizeof(vertex_id_t) * partition_num);
        data_ptr += sizeof(vertex_id_t) * partition_num;

        // Allocate and copy vertex arrays from mmap
        vertex_out_degree = alloc_vertex_array<vertex_id_t>();
        vertex_in_degree = alloc_vertex_array<vertex_id_t>();
        vertex_partition_id = alloc_vertex_array<partition_id_t>();

        memcpy(vertex_out_degree, data_ptr, sizeof(vertex_id_t) * v_num);
        data_ptr += sizeof(vertex_id_t) * v_num;
        memcpy(vertex_in_degree, data_ptr, sizeof(vertex_id_t) * v_num);
        data_ptr += sizeof(vertex_id_t) * v_num;
        memcpy(vertex_partition_id, data_ptr, sizeof(partition_id_t) * v_num);

        size_t adj_units_size = sizeof(AdjUnit<edge_data_t>) * local_e_num;

        // Calculate sizes for statistics
        size_t header_size = sizeof(GraphCacheHeader);
        size_t partition_arrays_size = sizeof(vertex_id_t) * partition_num * 2;
        size_t vertex_out_degree_size = sizeof(vertex_id_t) * v_num;
        size_t vertex_in_degree_size = sizeof(vertex_id_t) * v_num;
        size_t vertex_partition_id_size = sizeof(partition_id_t) * v_num;
        size_t header_and_arrays_size = header_size + partition_arrays_size 
            + vertex_out_degree_size + vertex_in_degree_size + vertex_partition_id_size;
        size_t adj_units_offset = header->adj_units_offset;  // Save before munmap
        size_t padding_size = adj_units_offset - header_and_arrays_size;
        size_t mmap_section_size = file_size - adj_units_offset;

        // Print cache load statistics
        printf("=== Partition %d: Loading graph cache ===\n", local_partition_id);
        printf("  Cache file: %s\n", cache_path.c_str());
        printf("  Header:                    %s (%zu bytes)\n", format_bytes(header_size).c_str(), header_size);
        printf("  Partition arrays:          %s (%zu bytes, %d partitions)\n", 
               format_bytes(partition_arrays_size).c_str(), partition_arrays_size, partition_num);
        printf("  Vertex out-degree array:   %s (%zu bytes, %u vertices) [mmap + memcpy]\n", 
               format_bytes(vertex_out_degree_size).c_str(), vertex_out_degree_size, v_num);
        printf("  Vertex in-degree array:    %s (%zu bytes, %u vertices) [mmap + memcpy]\n", 
               format_bytes(vertex_in_degree_size).c_str(), vertex_in_degree_size, v_num);
        printf("  Vertex partition-id array: %s (%zu bytes, %u vertices) [mmap + memcpy]\n", 
               format_bytes(vertex_partition_id_size).c_str(), vertex_partition_id_size, v_num);
        printf("  Padding (page alignment):  %s (%zu bytes)\n", format_bytes(padding_size).c_str(), padding_size);
        printf("  Adj units (edge data):     %s (%zu bytes, %lu edges, %zu bytes/edge) [MMAP - demand paging]\n", 
               format_bytes(adj_units_size).c_str(), adj_units_size, local_e_num, sizeof(AdjUnit<edge_data_t>));
        printf("  ----------------------------------------\n");
        printf("  Total file size:           %s (%zu bytes)\n", format_bytes(file_size).c_str(), file_size);
        printf("  Memory loaded immediately: %s (vertex arrays via mmap+memcpy)\n", 
               format_bytes(vertex_out_degree_size + vertex_in_degree_size + vertex_partition_id_size).c_str());
        printf("  Memory via mmap (on-demand): %s (adj_units)\n", format_bytes(mmap_section_size).c_str());

        // Unmap the header/vertex arrays portion, keep only adj_units mapped
        // We've already copied the data we need from the first part
        munmap(file_mmap_base, file_size);

        // mmap only the adj_units section
        // Use MAP_SHARED instead of MAP_PRIVATE for read-only file mapping
        // This ensures pages are treated as file-backed (not anonymous) pages:
        // - When memory is tight, these pages can be simply discarded (not swapped)
        // - Pages will be re-read from file on demand when accessed again
        csr = new EdgeContainer<edge_data_t>();
        csr->mmap_mode = true;
        csr->mmap_fd = fd;
        csr->mmap_size = mmap_section_size;
        csr->mmap_base = mmap(nullptr, csr->mmap_size, PROT_READ, 
                              MAP_SHARED, fd, adj_units_offset);

        if (csr->mmap_base == MAP_FAILED)
        {
            fprintf(stderr, "Error: mmap failed for adj_units\n");
            close(fd);
            delete csr;
            csr = nullptr;
            return false;
        }

        // Advise kernel about memory access pattern
        // MADV_RANDOM: random access pattern, don't read-ahead aggressively
        madvise(csr->mmap_base, csr->mmap_size, MADV_RANDOM);

        csr->adj_units = (AdjUnit<edge_data_t>*)csr->mmap_base;

        // Build adj_lists from vertex_out_degree
        csr->adj_lists = new AdjList<edge_data_t>[v_num];
        edge_id_t edge_idx = 0;
        for (vertex_id_t v_i = vertex_partition_begin[local_partition_id]; 
             v_i < vertex_partition_end[local_partition_id]; v_i++)
        {
            csr->adj_lists[v_i].begin = csr->adj_units + edge_idx;
            edge_idx += vertex_out_degree[v_i];
            csr->adj_lists[v_i].end = csr->adj_units + edge_idx;
        }

        // Initialize locks and distributed execution context
        send_locks = new std::mutex[partition_num];
        recv_locks = new std::mutex[partition_num];

        dist_exec_ctx.progress = new size_t*[worker_num];
        for (partition_id_t t_i = 0; t_i < worker_num; t_i++)
        {
            dist_exec_ctx.progress[t_i] = new size_t[partition_num];
        }

        printf("Partition %d: loaded graph from cache in %.3lfs (mmap mode)\n", 
               local_partition_id, timer.duration());
        return true;
    }

    // Load graph with cache support (tries cache first, falls back to normal load, then saves cache)
    void load_graph_with_cache(vertex_id_t v_num_param, const char* graph_path, 
                               const char* cache_path_prefix, bool load_as_undirected = false, 
                               GraphFormat graph_format = GF_Binary)
    {
        this->partition_num = get_mpi_size();
        this->local_partition_id = get_mpi_rank();

        // Try to load from cache if cache path is provided
        if (cache_path_prefix != nullptr)
        {
            this->v_num = v_num_param;  // Need this for cache validation
            if (load_graph_from_cache(cache_path_prefix))
            {
                printf("Partition %d: Successfully loaded from cache\n", local_partition_id);
                return;  // Successfully loaded from cache
            }
            // Cache load failed, fall through to normal loading
            printf("Partition %d: Cache not found or invalid, loading from original graph\n", 
                   local_partition_id);
        }

        // Normal graph loading
        load_graph(v_num_param, graph_path, load_as_undirected, graph_format);

        // Save to cache if cache path is provided
        if (cache_path_prefix != nullptr)
        {
            save_graph_to_cache(cache_path_prefix);
        }
    }

    // Original load_graph implementation
    void load_graph(vertex_id_t v_num_param, const char* graph_path, bool load_as_undirected = false, GraphFormat graph_format = GF_Binary)
    {
        Timer timer;

        this->v_num = v_num_param;
        this->partition_num = get_mpi_size();
        this->local_partition_id = get_mpi_rank();
        this->local_e_num = 0;

        Edge<edge_data_t> *read_edges;
        edge_id_t read_e_num;
        if (graph_format == GF_Binary)
        {
            read_graph(graph_path, local_partition_id, partition_num, read_edges, read_e_num);
        } else if (graph_format == GF_Edgelist)
        {
            read_edgelist(graph_path, local_partition_id, partition_num, read_edges, read_e_num);
        } else
        {
            fprintf(stderr, "Unsupported graph formant");
            exit(1);
        }
        if (load_as_undirected)
        {
            Edge<edge_data_t> *undirected_edges = new Edge<edge_data_t>[read_e_num * 2];
#pragma omp parallel for
            for (edge_id_t e_i = 0; e_i < read_e_num; e_i++)
            {
                undirected_edges[e_i * 2] = read_edges[e_i];
                std::swap(read_edges[e_i].src, read_edges[e_i].dst);
                undirected_edges[e_i * 2 + 1] = read_edges[e_i];
            }
            delete []read_edges;
            read_edges = undirected_edges;
            read_e_num *= 2;
        }

        this->vertex_out_degree = alloc_vertex_array<vertex_id_t>();
        this->vertex_in_degree = alloc_vertex_array<vertex_id_t>();
        std::vector<vertex_id_t> local_vertex_degree(v_num, 0);
        for (edge_id_t e_i = 0; e_i < read_e_num; e_i++) 
        {
            local_vertex_degree[read_edges[e_i].src]++;
        }
        // 单分区优化：跳过 MPI_Allreduce
        if (partition_num == 1)
        {
            std::copy(local_vertex_degree.begin(), local_vertex_degree.end(), vertex_out_degree);
        }
        else
        {
            MPI_Allreduce(local_vertex_degree.data(),  vertex_out_degree, v_num, get_mpi_data_type<vertex_id_t>(), MPI_SUM, MPI_COMM_WORLD);
        }

        std::fill(local_vertex_degree.begin(), local_vertex_degree.end(), 0);
        for (edge_id_t e_i = 0; e_i < read_e_num; e_i++) 
        {
            local_vertex_degree[read_edges[e_i].dst] ++;
        }
        // 单分区优化：跳过 MPI_Allreduce
        if (partition_num == 1)
        {
            std::copy(local_vertex_degree.begin(), local_vertex_degree.end(), vertex_in_degree);
        }
        else
        {
            MPI_Allreduce(local_vertex_degree.data(),  vertex_in_degree, v_num, get_mpi_data_type<vertex_id_t>(), MPI_SUM, MPI_COMM_WORLD);
        }

        vertex_partition_begin = new vertex_id_t[partition_num];
        vertex_partition_end = new vertex_id_t[partition_num];
        edge_id_t total_workload = 0;
        e_num = 0;
        for (vertex_id_t v_i = 0; v_i < v_num; v_i++)
        {
            total_workload += 5 + vertex_out_degree[v_i];
            e_num += vertex_out_degree[v_i];
        }
        edge_id_t workload_per_node = (total_workload + partition_num - 1) / partition_num;
        for (partition_id_t p_i = 0; p_i < partition_num; p_i++)
        {
            if (p_i == 0)
            {
                vertex_partition_begin[p_i] = 0;
            } else
            {
                vertex_partition_begin[p_i] = vertex_partition_end[p_i - 1];
            }
            vertex_partition_end[p_i] = vertex_partition_begin[p_i];
            edge_id_t workload = 0;
            for (vertex_id_t v_i = vertex_partition_begin[p_i]; v_i < v_num && workload < workload_per_node; v_i++)
            {
                workload += 5 + vertex_out_degree[v_i];
                vertex_partition_end[p_i]++;
            }
#ifdef PERF_PROF
            if (local_partition_id == 0)
            {
                printf("partition %d: %u %u (%zu %zu)\n", p_i, vertex_partition_begin[p_i], vertex_partition_end[p_i], workload, workload_per_node);
            }
#endif
        }
        assert(vertex_partition_end[partition_num - 1] == v_num);

        vertex_partition_id = alloc_vertex_array<partition_id_t>();
        for (partition_id_t p_i = 0; p_i < partition_num; p_i++)
        {
            for (vertex_id_t v_i = vertex_partition_begin[p_i]; v_i < vertex_partition_end[p_i]; v_i++)
            {
                vertex_partition_id[v_i] = p_i;
            }
        }

        local_e_num = 0;
        for (vertex_id_t v_i = vertex_partition_begin[local_partition_id]; v_i < vertex_partition_end[local_partition_id]; v_i++)
        {
            local_e_num += vertex_out_degree[v_i];
        }
        Edge<edge_data_t> *local_edges = new Edge<edge_data_t>[local_e_num];

        shuffle_edges(read_edges, read_e_num, local_edges, local_e_num);
        csr = new EdgeContainer<edge_data_t>();
        build_edge_container(local_edges, local_e_num, csr, vertex_out_degree);
        delete []read_edges;
        delete []local_edges;

        send_locks = new std::mutex[partition_num];
        recv_locks = new std::mutex[partition_num];

        dist_exec_ctx.progress = new size_t*[worker_num];
        for (partition_id_t t_i = 0; t_i < worker_num; t_i++)
        {
            dist_exec_ctx.progress[t_i] = new size_t[partition_num];
        }

#ifdef PERF_PROF
        printf("finish build graph, time %.3lfs\n", timer.duration());
#endif
    }

    void set_msg_buffer(size_t max_msg_num, size_t max_msg_size)
    {
        if (thread_local_msg_buffer == nullptr)
        {
            thread_local_msg_buffer = new MessageBuffer*[worker_num];
            #pragma omp parallel
            {
                int worker_id = omp_get_thread_num();
                thread_local_msg_buffer[worker_id] = new MessageBuffer();
            }
        }
        if (msg_send_buffer == nullptr)
        {
            msg_send_buffer = new MessageBuffer*[partition_num];
            for (partition_id_t p_i = 0; p_i < partition_num; p_i++)
            {
                msg_send_buffer[p_i] = new MessageBuffer();
            }
        }
        if (msg_recv_buffer == nullptr)
        {
            msg_recv_buffer = new MessageBuffer*[partition_num];
            for (partition_id_t p_i = 0; p_i < partition_num; p_i++)
            {
                msg_recv_buffer[p_i] = new MessageBuffer();
            }
        }

        size_t local_buf_size = max_msg_size * THREAD_LOCAL_BUF_CAPACITY;
        #pragma omp parallel
        {
            int worker_id = omp_get_thread_num();
            if (thread_local_msg_buffer[worker_id]->sz < local_buf_size)
            {
                thread_local_msg_buffer[worker_id]->alloc(local_buf_size);
            }
        }
        size_t comm_buf_size = max_msg_size * max_msg_num;
        for (partition_id_t p_i = 0; p_i < partition_num; p_i++)
        {
            if (msg_send_buffer[p_i]->sz < comm_buf_size)
            {
                msg_send_buffer[p_i]->alloc(comm_buf_size);
            }
            if (msg_recv_buffer[p_i]->sz < comm_buf_size)
            {
                msg_recv_buffer[p_i]->alloc(comm_buf_size);
            }
        }
    }

    void free_msg_buffer()
    {
        if (thread_local_msg_buffer != nullptr)
        {
            for (partition_id_t t_i = 0; t_i < worker_num; t_i ++)
            {
                delete thread_local_msg_buffer[t_i];
            }
            delete []thread_local_msg_buffer;
        }
        if (msg_send_buffer != nullptr)
        {
            for (partition_id_t p_i = 0; p_i < partition_num; p_i++)
            {
                delete msg_send_buffer[p_i];
            }
            delete []msg_send_buffer;
        }
        if (msg_recv_buffer != nullptr)
        {
            for (partition_id_t p_i = 0; p_i < partition_num; p_i++)
            {
                delete msg_recv_buffer[p_i];
            }
            delete []msg_recv_buffer;
        }
    }

    template<typename msg_data_t>
    void emit(vertex_id_t dst_id, msg_data_t data, int worker_id)
    {
        typedef Message<msg_data_t> msg_t;
        msg_t* buf_data = (msg_t*)thread_local_msg_buffer[worker_id]->data;
        auto &count = thread_local_msg_buffer[worker_id]->count;
        buf_data[count].dst_vertex_id = dst_id;
        buf_data[count].data = data;
        count++;
#ifdef UNIT_TEST
        thread_local_msg_buffer[worker_id]->self_check<msg_t>();
        assert(dst_id < v_num);
#endif
        if (count == THREAD_LOCAL_BUF_CAPACITY)
        {
            flush_thread_local_msg_buffer<msg_t>(worker_id);
        }
    }


    template<typename msg_data_t>
    void emit(vertex_id_t dst_id, msg_data_t data)
    {
        emit(dst_id, data, omp_get_thread_num());
    }

    template<typename msg_t>
    void flush_thread_local_msg_buffer(partition_id_t worker_id)
    {
        auto local_buf = thread_local_msg_buffer[worker_id];
        msg_t *local_data = (msg_t*)local_buf->data;
        auto &local_msg_count = local_buf->count;
        if (local_msg_count != 0)
        {
            vertex_id_t dst_count[partition_num];
            std::fill(dst_count, dst_count + partition_num, 0);
            for (vertex_id_t m_i = 0; m_i < local_msg_count; m_i++)
            {
                dst_count[vertex_partition_id[local_data[m_i].dst_vertex_id]] ++;
            }
            msg_t *dst_data_pos[partition_num];
            size_t end_data_pos[partition_num];
            for (partition_id_t p_i = 0; p_i < partition_num; p_i++)
            {
                vertex_id_t start_pos = __sync_fetch_and_add(&msg_send_buffer[p_i]->count, dst_count[p_i]);
#ifdef UNIT_TEST
                msg_send_buffer[p_i]->self_check<msg_t>();
#endif
                dst_data_pos[p_i] = (msg_t*)(msg_send_buffer[p_i]->data) + start_pos;
                end_data_pos[p_i] = start_pos + dst_count[p_i];
            }
            for (vertex_id_t m_i = 0; m_i < local_msg_count; m_i++)
            {
                *(dst_data_pos[vertex_partition_id[local_data[m_i].dst_vertex_id]]++) =  local_data[m_i];
            }
            for (partition_id_t p_i = 0; p_i < partition_num; p_i++)
            {
                dist_exec_ctx.progress[worker_id][p_i] = end_data_pos[p_i];
            }
            local_msg_count = 0;
        }
    }

    void notify_progress(vertex_id_t progress_begin, vertex_id_t progress_end, vertex_id_t workload, bool phased_exec)
    {
        int phase_num = phased_exec ? DISTRIBUTEDEXECUTIONCTX_PHASENUM : 1;
        if (phase_num > 1)
        {
            vertex_id_t work_per_phase = workload / phase_num + 1;
            int phase_begin = 0;
            while (progress_begin >= work_per_phase)
            {
                phase_begin ++;
                progress_begin -= work_per_phase;
            }
            int phase_end = 0;
            while (progress_end >= work_per_phase)
            {
                phase_end ++;
                progress_end -= work_per_phase;
            }
            if (phase_end == phase_num)
            {
                phase_end --;
            }
            for (int phase_i = phase_begin; phase_i < phase_end; phase_i++)
            {
                dist_exec_ctx.phase_locks[phase_i].unlock();
                __sync_fetch_and_add(&dist_exec_ctx.unlocked_phase, 1);
            }
        }
    }

    // 单分区优化版本：跳过 MPI 通信，直接执行本地操作
    // 这在单机测试或 perf 分析时可以避免 opal_progress 的开销
    template<typename msg_data_t>
    size_t distributed_execute_single_partition(
        std::function<void(void)> msg_producer,
        std::function<void(Message<msg_data_t> *, Message<msg_data_t> *)> msg_consumer,
        Message<msg_data_t> *zero_copy_data = nullptr
    )
    {
        typedef Message<msg_data_t> msg_t;

        // 执行消息生产
        msg_producer();

        // 刷新线程本地缓冲区到发送缓冲区
        size_t flush_workload = 0;
        for (partition_id_t t_i = 0; t_i < worker_num; t_i++)
        {
            flush_workload += thread_local_msg_buffer[t_i]->count;
        }
#pragma omp parallel for if (flush_workload * 2 >= OMP_PARALLEL_THRESHOLD)
        for (partition_id_t t_i = 0; t_i < worker_num; t_i++)
        {
            flush_thread_local_msg_buffer<msg_t>(t_i);
        }

        // 单分区模式下，发送缓冲区的数据就是接收缓冲区的数据
        size_t msg_num = 0;
        if (zero_copy_data == nullptr)
        {
            size_t data_amount = msg_send_buffer[0]->count;
            msg_num = data_amount;
            msg_t* data_begin = (msg_t*)(msg_send_buffer[0]->data);
            msg_t* data_end = data_begin + data_amount;
            msg_consumer(data_begin, data_end);
        }
        else
        {
            // zero_copy 模式下，数据已经在 zero_copy_data 中
            // 需要计算实际接收到的消息数量
            size_t data_amount = msg_send_buffer[0]->count;
            msg_num = data_amount;
            // 将数据从 msg_send_buffer 复制到 zero_copy_data
            msg_t* src = (msg_t*)(msg_send_buffer[0]->data);
            for (size_t i = 0; i < data_amount; i++)
            {
                zero_copy_data[i] = src[i];
            }
            msg_consumer(zero_copy_data, zero_copy_data + data_amount);
        }

        // 重置发送缓冲区
        msg_send_buffer[0]->count = 0;

        return msg_num;
    }

    template<typename msg_data_t>
    size_t distributed_execute(
        std::function<void(void)> msg_producer,
        std::function<void(Message<msg_data_t> *, Message<msg_data_t> *)> msg_consumer,
        Message<msg_data_t> *zero_copy_data = nullptr,
        bool phased_exec = false
    )
    {
        typedef Message<msg_data_t> msg_t;
        Timer timer;

        // 单分区优化：跳过 MPI 通信，直接执行本地操作
        if (partition_num == 1)
        {
            return distributed_execute_single_partition<msg_data_t>(msg_producer, msg_consumer, zero_copy_data);
        }

        int phase_num = phased_exec ? DISTRIBUTEDEXECUTIONCTX_PHASENUM : 1;
        for (int phase_i = 0; phase_i < phase_num; phase_i++)
        {
            dist_exec_ctx.phase_locks[phase_i].lock();
        }
        for (partition_id_t t_i = 0; t_i < worker_num; t_i++)
        {
            for (partition_id_t p_i = 0; p_i < partition_num; p_i++)
            {
                dist_exec_ctx.progress[t_i][p_i] = 0;
            }
        }
        dist_exec_ctx.unlocked_phase = 0;
        for (partition_id_t p_i = 0; p_i < partition_num; p_i++)
        {
            recv_locks[p_i].lock();
        }
        volatile size_t zero_copy_recv_count = 0;
        std::thread recv_thread([&](){
            for (partition_id_t p_i = 0; p_i < partition_num; p_i++)
            {
                msg_recv_buffer[p_i]->count = 0;
            }
            std::vector<MPI_Request*> requests[partition_num];
            auto recv_func = [&] (partition_id_t src)
            {
                MPI_Status prob_status;
                MPI_Probe(src, Tag_Msg, MPI_COMM_WORLD, &prob_status);
                int sz;
                MPI_Get_count(&prob_status, get_mpi_data_type<char>(), &sz);
                //printf("recv %u <- %u: %zu\n", local_partition_id, src, sz / sizeof(msg_t));
                MPI_Request *recv_req = new MPI_Request();
                requests[src].push_back(recv_req);
                if (zero_copy_data == nullptr)
                {
                    MPI_Irecv(((msg_t*)msg_recv_buffer[src]->data) + msg_recv_buffer[src]->count, sz, get_mpi_data_type<char>(), src, Tag_Msg, MPI_COMM_WORLD, recv_req);
                    msg_recv_buffer[src]->count += sz / sizeof(msg_t);
                    msg_recv_buffer[src]->template self_check<msg_t>();
                } else
                {
                    MPI_Irecv(zero_copy_data + zero_copy_recv_count, sz, get_mpi_data_type<char>(), src, Tag_Msg, MPI_COMM_WORLD, recv_req);
                    zero_copy_recv_count += sz / sizeof(msg_t);
                }
            };
            for (int phase_i = 0; phase_i < phase_num; phase_i ++)
            {
                if (phase_i + 1 == phase_num)
                {
                    for (partition_id_t step = 0; step < partition_num; step++)
                    {
                        partition_id_t src = (partition_num + local_partition_id - step) % partition_num;
                        recv_func(src);
                    }
                } else
                {
                    partition_id_t src = (partition_num + local_partition_id - phase_i % partition_num) % partition_num;
                    recv_func(src);
                }
            }
            for (partition_id_t step = 0; step < partition_num; step++)
            {
                partition_id_t src = (partition_num + local_partition_id - step) % partition_num;
                for (auto req : requests[src])
                {
                    MPI_Status status;
                    MPI_Wait(req, &status);
                    delete req;
                }
                recv_locks[src].unlock();
            }
        });

        std::thread send_thread([&](){
            size_t send_progress[partition_num];
            for (partition_id_t p_i = 0; p_i < partition_num; p_i++)
            {
                send_progress[p_i] = 0;
            }
            std::vector<MPI_Request*> requests;
            auto send_func = [&] (partition_id_t dst, size_t diff)
            {
                msg_send_buffer[dst]->template self_check<msg_t>();
                MPI_Request* req = new MPI_Request();
                requests.push_back(req);
                MPI_Isend(((msg_t*)msg_send_buffer[dst]->data) + send_progress[dst], diff * sizeof(msg_t), get_mpi_data_type<char>(), dst, Tag_Msg, MPI_COMM_WORLD, req);
#ifdef PERF_PROF
                if (local_partition_id == 0)
                {
                    printf("end send %u -> %u: %zu time %lf\n", local_partition_id, dst, diff, timer.duration());
                }
#endif
                send_progress[dst] += diff;
            };
            for (int phase_i = 0; phase_i < phase_num; phase_i++)
            {
                dist_exec_ctx.phase_locks[phase_i].lock();
                if (phase_i + 1 == phase_num)
                {
                    for (partition_id_t step = 0; step < partition_num; step++)
                    {
                        partition_id_t dst = (local_partition_id + step) % partition_num;
                        size_t max_progress = 0;
                        for (partition_id_t t_i = 0; t_i < worker_num; t_i++)
                        {
                            volatile size_t temp_val = dist_exec_ctx.progress[t_i][dst];
                            if (temp_val > max_progress)
                            {
                                max_progress = temp_val;
                            }
                        }
                        size_t diff = max_progress - send_progress[dst];
                        send_func(dst, diff);
                    }
                } else
                {
                    partition_id_t dst = (local_partition_id + phase_i) % partition_num;
                    size_t min_progress = UINT_MAX;
                    for (partition_id_t t_i = 0; t_i < worker_num; t_i++)
                    {
                        volatile size_t temp_val = dist_exec_ctx.progress[t_i][dst];
                        if (temp_val < min_progress)
                        {
                            min_progress = temp_val;
                        }
                    }
                    size_t diff = min_progress - send_progress[dst];
                    send_func(dst, diff);
                }
                dist_exec_ctx.phase_locks[phase_i].unlock();
            }
            for (partition_id_t p_i = 0; p_i < partition_num; p_i++)
            {
                msg_send_buffer[p_i]->count = 0;
            }
            for (auto req : requests)
            {
                MPI_Status status;
                MPI_Wait(req, &status);
                delete req;
            }
        });

        msg_producer();

        size_t flush_workload = 0;
        for (partition_id_t t_i = 0; t_i < worker_num; t_i++)
        {
            flush_workload += thread_local_msg_buffer[t_i]->count;
        }
#pragma omp parallel for if (flush_workload * 2 >= OMP_PARALLEL_THRESHOLD)
        for (partition_id_t t_i = 0; t_i < worker_num; t_i++)
        {
            flush_thread_local_msg_buffer<msg_t>(t_i);
        }

        for (int phase_i = dist_exec_ctx.unlocked_phase; phase_i < phase_num; phase_i++)
        {
            dist_exec_ctx.phase_locks[phase_i].unlock();
        }
#ifdef PERF_PROF
        if (local_partition_id == 0)
        {
            printf("%u: finish msg_producer in %lfs\n", local_partition_id, timer.duration());
        }
#endif

        size_t msg_num = 0;
        for (int step = 0; step < partition_num; step++)
        {
            partition_id_t src_partition_id = (partition_num + local_partition_id - step) % partition_num;
            recv_locks[src_partition_id].lock();
            if (zero_copy_data == nullptr)
            {
                size_t data_amount = msg_recv_buffer[src_partition_id]->count;
                msg_num += data_amount;
                msg_t* data_begin = (msg_t*)(msg_recv_buffer[src_partition_id]->data);
                msg_t* data_end = data_begin + data_amount;
                msg_consumer(data_begin, data_end);
            }
            recv_locks[src_partition_id].unlock();
        }
        if (zero_copy_data != nullptr)
        {
            msg_consumer(zero_copy_data, zero_copy_data + zero_copy_recv_count);
            msg_num = zero_copy_recv_count;
        }
#ifdef PERF_PROF
        if (local_partition_id == 0)
        {
            printf("%u: finish msg_consumer in %lfs\n", local_partition_id, timer.duration());
        }
#endif
        recv_thread.join();
        send_thread.join();
#ifdef PERF_PROF
        if (local_partition_id == 0)
        {
            printf("%u: finish transmission in %lfs\n", local_partition_id, timer.duration());
        }
#endif
        size_t glb_msg_num;
        MPI_Allreduce(&msg_num, &glb_msg_num, 1, get_mpi_data_type<size_t>(), MPI_SUM, MPI_COMM_WORLD);
        return glb_msg_num;
    }

    template<typename reducer_data_t>
    reducer_data_t process_vertices(std::function<reducer_data_t(vertex_id_t)> process)
    {
        vertex_id_t progress = vertex_partition_begin[local_partition_id];
        vertex_id_t step_length = PARALLEL_CHUNK_SIZE;
        reducer_data_t reducer = 0;
#pragma omp parallel reduction(+:reducer)
        {
            vertex_id_t work_begin, work_end;
            while ((work_begin = __sync_fetch_and_add(&progress, step_length)) < vertex_partition_end[local_partition_id])
            {
                vertex_id_t work_end = std::min(work_begin + step_length, vertex_partition_end[local_partition_id]);
                for (vertex_id_t v_i = work_begin; v_i != work_end; v_i++)
                {
                    reducer += process(v_i);
                }
            }
        }
        // 单分区优化：跳过 MPI_Allreduce
        if (partition_num == 1)
        {
            return reducer;
        }
        reducer_data_t glb_reducer;
        MPI_Allreduce(&reducer, &glb_reducer, 1, get_mpi_data_type<reducer_data_t>(), MPI_SUM, MPI_COMM_WORLD);
        return glb_reducer;
    }
};
