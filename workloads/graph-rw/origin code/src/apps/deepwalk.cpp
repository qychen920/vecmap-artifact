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

#include "walk.hpp"
#include "option_helper.hpp"
#include "deepwalk.hpp"
#include "util.hpp"

template<typename edge_data_t>
void run(WalkEngine<edge_data_t, EmptyData> *graph, STruncatedRandomWalkOptionHelper *opt)
{
    // Set thread count if specified
    if (opt->num_threads > 0)
    {
        graph->set_concurrency(opt->num_threads);
    }

    // Load graph with optional cache support
    if (opt->use_cache)
    {
        graph->load_graph_with_cache(opt->v_num, opt->graph_path.c_str(), 
                                     opt->cache_path.c_str(), opt->make_undirected);
    }
    else
    {
        graph->load_graph(opt->v_num, opt->graph_path.c_str(), opt->make_undirected);
    }
    
    WalkConfig walk_conf;
    if (!opt->output_path.empty())
    {
        walk_conf.set_output_file(opt->output_path.c_str());
    }
    if (opt->set_rate)
    {
        walk_conf.set_walk_rate(opt->rate);
    }
    deepwalk(graph, opt->walker_num, opt->walk_length, &walk_conf);
}

int main(int argc, char** argv)
{
    MPI_Instance mpi_instance(&argc, &argv);

    STruncatedRandomWalkOptionHelper opt;
    opt.parse(argc, argv);

    // 设置随机种子（必须在创建 WalkEngine 之前）
    if (opt.use_fixed_seed)
    {
        StdRandNumGenerator::set_global_seed(opt.random_seed);
    }

    if (opt.static_comp.compare("weighted") == 0)
    {
        WalkEngine<real_t, EmptyData> graph;
        run(&graph, &opt);
    } else if(opt.static_comp.compare("unweighted") == 0)
    {
        WalkEngine<EmptyData, EmptyData> graph;
        run(&graph, &opt);
    } else
    {
        exit(1);
    }
    return 0;
}
