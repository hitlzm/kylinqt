//
// Created by root on 2023/5/23.
//

#ifndef PHYTIUM_FASTDEPLOY_PHY_UTILS_H
#define PHYTIUM_FASTDEPLOY_PHY_UTILS_H
#include <vector>
#include <unistd.h>
#include <iostream>

#include <opencv2/dnn.hpp>
#include <opencv2/core/utils/filesystem.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/core/core.hpp>
#include <opencv2/highgui/highgui.hpp>
#include <opencv2/core/mat.hpp>

//Detection
struct Detection
{
    int   class_id;
    float confidence;
    cv::Rect box;
};

struct CLS_RESULT {
    std::string class_name;
    int         class_id;
    float       score;
};

struct Face_Detection
{
    float   score;
    std::vector<float> landmark;
    cv::Rect2d box;
};

struct Fire_Detection
{
    float   score;
    cv::Rect2d box;
};

class Utils {
public:
    Utils(){};
    ~Utils(){};

public:

    void visualize(cv::Mat &image, std::vector<float>& det_result, int& label, float& score);

   


};

#endif //PHYTIUM_FASTDEPLOY_PHY_UTILS_H
