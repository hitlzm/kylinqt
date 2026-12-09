/*!
******************************************************************************
 @file   :PhyAIEngine.h

 @brief  Phytium AI Inference Engine Interface

 @Author Phytium Technologies

 @date   10/20/2022

 @License  MIT

  Copyright (c) Phytium Technologies Ltd.

  Permission is hereby granted, free of charge, to any person obtaining a copy
  of this software and associated documentation files (the "Software"), to deal
  in the Software without restriction, including without limitation the rights
  to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
  copies of the Software, and to permit persons to whom the Software is
  furnished to do so, subject to the following conditions:

  The above copyright notice and this permission notice shall be included in
  all copies or substantial portions of the Software. (writen by lijiannan)

  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL THE
  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
  OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
  THE SOFTWARE.

 \n<b>Description:</b>\n
         This file is automatically updated by the build system to contain
         the correct version information.

 \n<b>Platform:</b>\n
         Platform Independent

******************************************************************************/

#ifndef _PHY_AI_ENGINEVR_H
#define _PHY_AI_ENGINEVR_H

#include <chrono>
#include <vector>
#include <fstream>
#include <iostream>
#include <iterator>
#include <algorithm>
#include <queue>
#include <sys/time.h>
#include <unistd.h>
#include <mutex>
#include <map>
#include <opencv2/dnn.hpp>
#include <opencv2/core/utils/filesystem.hpp>


// struct
typedef struct _cvMatInfo{
    int        ndims;
    int       *sizes;
    int        type;
}cvMatInfo;

// class phyAIEngine
class phyAIEngine
{
public:
    phyAIEngine();
    ~phyAIEngine();

    //graph
    int init_graph(std::string &file_str, int nExectIndex = 0);
    int execute_graph(const std::vector<cv::Mat>& in_data, std::vector<cv::Mat>& out_mats, int nExectIndex = 0);
    int execute_graph(std::map<void*, size_t>& in_data, std::map<void*, size_t>& out_data, int nExectIndex = 0);
    
    //pipe
    int init_pipe(std::string &file_str);
    int setInput_pipe(const std::vector<cv::Mat>& in_data);
    int setInput_pipe(const std::map<void*, size_t>& in_data);
    int getOutput_pipe(std::vector<cv::Mat>& out_mats);
    int getOutput_pipe(std::map<void*, size_t>& out_data);

private:
    int nna_id = 0;
    int gpu_id = 0;
    int num_inputs;
    std::string input_name;
};

#endif
