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

#include <sys/time.h>
#include <sys/resource.h>
#include <assert.h>

#include <random>
#include <chrono>

#include "type.hpp"
#include "constants.hpp"

class RandNumGenerator
{
public:
    virtual vertex_id_t gen(vertex_id_t upper_bound) = 0;
    virtual float gen_float(float upper_bound) = 0;
    virtual ~RandNumGenerator() {}
};

// 全局种子管理器（使用函数内静态变量实现，兼容 C++11）
struct GlobalSeedManager
{
    int64_t seed;      // -1 表示使用随机种子
    int64_t counter;   // 用于给每个线程分配不同的种子
    
    GlobalSeedManager() : seed(-1), counter(0) {}
    
    static GlobalSeedManager& instance()
    {
        static GlobalSeedManager mgr;
        return mgr;
    }
};

class StdRandNumGenerator : public RandNumGenerator
{
    std::random_device *rd;
    std::mt19937 *mt;
    
public:
    // 设置全局固定种子（在创建任何 StdRandNumGenerator 之前调用）
    static void set_global_seed(int64_t seed)
    {
        GlobalSeedManager::instance().seed = seed;
        GlobalSeedManager::instance().counter = 0;
    }
    
    static int64_t get_global_seed()
    {
        return GlobalSeedManager::instance().seed;
    }
    
    StdRandNumGenerator()
    {
        rd = new std::random_device();
        int64_t global_seed = GlobalSeedManager::instance().seed;
        if (global_seed >= 0)
        {
            // 使用全局种子 + 计数器，确保每个线程的生成器有不同但确定的种子
            int64_t my_seed = global_seed + GlobalSeedManager::instance().counter++;
            mt = new std::mt19937(static_cast<uint32_t>(my_seed));
        }
        else
        {
            mt = new std::mt19937((*rd)());
        }
    }

    // 拷贝构造函数 - 深拷贝，保存 mt19937 的完整状态
    StdRandNumGenerator(const StdRandNumGenerator& other)
    {
        rd = new std::random_device();
        mt = new std::mt19937(*other.mt);  // std::mt19937 支持拷贝，会复制完整的内部状态
    }

    // 拷贝赋值运算符 - 恢复 mt19937 的状态
    StdRandNumGenerator& operator=(const StdRandNumGenerator& other)
    {
        if (this != &other)
        {
            *mt = *other.mt;  // 复制 mt19937 状态，不需要重新分配内存
        }
        return *this;
    }

    // 移动构造函数
    StdRandNumGenerator(StdRandNumGenerator&& other) noexcept
        : rd(other.rd), mt(other.mt)
    {
        other.rd = nullptr;
        other.mt = nullptr;
    }

    // 移动赋值运算符
    StdRandNumGenerator& operator=(StdRandNumGenerator&& other) noexcept
    {
        if (this != &other)
        {
            delete mt;
            delete rd;
            rd = other.rd;
            mt = other.mt;
            other.rd = nullptr;
            other.mt = nullptr;
        }
        return *this;
    }

    ~StdRandNumGenerator()
    {
        delete mt;
        delete rd;
    }

    vertex_id_t gen(vertex_id_t upper_bound)
    {
        std::uniform_int_distribution<vertex_id_t> dis(0, upper_bound - 1);
        return dis(*mt);
    }
    float gen_float(float upper_bound)
    {
        std::uniform_real_distribution<float> dis(0.0, upper_bound);
        return dis(*mt);
    }
};

//Timer is used for performance profiling
class Timer
{
    std::chrono::time_point<std::chrono::system_clock> _start = std::chrono::system_clock::now();
public:
    void restart()
    {
        _start = std::chrono::system_clock::now();
    }
    double duration()
    {
        std::chrono::duration<double> diff = std::chrono::system_clock::now() - _start;
        return diff.count();
    }
    static double current_time()
    {
        std::chrono::duration<double> val = std::chrono::system_clock::now().time_since_epoch();
        return val.count();
    }
};

class MessageBuffer
{
    char padding[L1_CACHE_LINE_SIZE - sizeof(size_t) - sizeof(bool) - sizeof(vertex_id_t) - sizeof(void*)];
    bool is_private_data;
public:
    size_t sz;
    size_t count;
    void *data;
    MessageBuffer()
    {
        sz = 0;
        count = 0;
        data = nullptr;
        is_private_data = false;
    }
    MessageBuffer(size_t _sz, void* _data = nullptr) : MessageBuffer()
    {
#ifdef UNIT_TEST
        assert(data == nullptr);
#endif
        alloc(_sz, _data);
    }
    void alloc(size_t _sz, void *_data = nullptr)
    {
        if (data != nullptr && is_private_data == true)
        {
            delete [](char*)data;
        }
        sz = _sz;
        count = 0;
        if (_data == nullptr)
        {
            data = new char[sz];
            is_private_data = true;
        } else
        {
            data = _data;
            is_private_data = false;
        }
    }

    ~MessageBuffer()
    {
        if (data != nullptr && is_private_data == true)
        {
            delete [](char*)data;
        }
    }

    template<typename data_t>
    void write(data_t *val)
    {
        ((data_t*)data)[count++] = *val;
#ifdef UNIT_TEST
        self_check<data_t>();
#endif
    }

    void clear()
    {
        count = 0;
    }

    template<typename data_t>
    void self_check()
    {
        assert(sz >= count * sizeof(data_t));
    }
};
