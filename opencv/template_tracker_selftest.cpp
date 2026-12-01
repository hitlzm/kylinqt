#include "opencv/targettracker.h"

#include <opencv2/imgproc.hpp>

#include <cmath>
#include <cstdlib>
#include <iostream>

namespace {

cv::Mat syntheticFrame(const cv::Rect &target, int phase, bool drawTarget)
{
    cv::Mat frame(240, 320, CV_8UC1);
    cv::RNG rng(0x13579 + phase);
    rng.fill(frame, cv::RNG::NORMAL, 70.0, 12.0);

    if (!drawTarget) {
        return frame;
    }

    cv::rectangle(frame, target, cv::Scalar(18), cv::FILLED);
    cv::rectangle(frame, target, cv::Scalar(238), 1);
    cv::line(frame,
             cv::Point(target.x + 3, target.y + target.height - 4),
             cv::Point(target.x + target.width - 4, target.y + 3),
             cv::Scalar(225), 2);
    cv::circle(frame,
               cv::Point(target.x + target.width / 2,
                         target.y + target.height / 2),
               4, cv::Scalar(180), cv::FILLED);
    return frame;
}

void drawSyntheticTarget(cv::Mat &frame, const cv::Rect &target)
{
    cv::rectangle(frame, target, cv::Scalar(18), cv::FILLED);
    cv::rectangle(frame, target, cv::Scalar(238), 1);
    cv::line(frame,
             cv::Point(target.x + 3, target.y + target.height - 4),
             cv::Point(target.x + target.width - 4, target.y + 3),
             cv::Scalar(225), 2);
    cv::circle(frame,
               cv::Point(target.x + target.width / 2,
                         target.y + target.height / 2),
               4, cv::Scalar(180), cv::FILLED);
}

cv::Mat similarStaticBackground()
{
    cv::Mat frame(240, 320, CV_8UC1);
    cv::RNG rng(0x2468);
    rng.fill(frame, cv::RNG::NORMAL, 96.0, 4.0);
    cv::rectangle(frame, cv::Rect(24, 36, 84, 10), cv::Scalar(120), 2);
    cv::rectangle(frame, cv::Rect(205, 54, 70, 16), cv::Scalar(78), 2);
    cv::circle(frame, cv::Point(138, 102), 7, cv::Scalar(116), 1);
    cv::line(frame, cv::Point(112, 71), cv::Point(141, 126),
             cv::Scalar(82), 1);
    return frame;
}

void drawSimilarTarget(cv::Mat &frame, const cv::Rect &target)
{
    cv::rectangle(frame, target, cv::Scalar(104), cv::FILLED);
    cv::rectangle(frame, target, cv::Scalar(112), 1);
    cv::line(frame, cv::Point(target.x + 2, target.y + target.height - 2),
             cv::Point(target.x + target.width - 2, target.y + 2),
             cv::Scalar(90), 1);
}

float centerError(const TrackResult &result, const cv::Rect &target)
{
    const float expectedX = target.x + target.width * 0.5f;
    const float expectedY = target.y + target.height * 0.5f;
    const float dx = result.center.x - expectedX;
    const float dy = result.center.y - expectedY;
    return std::sqrt(dx * dx + dy * dy);
}

void require(bool condition, const char *message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

void testMovingTarget()
{
    TargetTracker tracker;
    TrackConfig config;
    config.maxCoastFrames = 3;
    tracker.setConfig(config);

    cv::Rect target(80, 100, 24, 24);
    cv::Mat first = syntheticFrame(target, 0, true);
    require(tracker.initialize(first, cv::Rect2f(target), 0),
            "moving target initialization");

    qint64 timestampNs = 0;
    for (int frameIndex = 0; frameIndex < 20; ++frameIndex) {
        target.x = 80 + frameIndex * 3;
        cv::Mat frame = syntheticFrame(target, frameIndex + 1, true);
        timestampNs += 33333333;
        const TrackResult result = tracker.process(frame, timestampNs);
        require(result.status == TrackStatus::Tracking,
                "moving target remains in tracking state");
        const float error = centerError(result, target);
        if (error > 5.0f) {
            std::cerr << "moving frame " << frameIndex
                      << " target=(" << target.x << "," << target.y << ")"
                      << " result=(" << result.center.x << ","
                      << result.center.y << ")"
                      << " error=" << error
                      << " confidence=" << result.confidence
                      << " appearance=" << result.appearance
                      << " status=" << TargetTracker::statusName(result.status)
                      << '\n';
            require(false, "moving target center follows local SSD peak");
        }
        require(result.confidence >= config.acceptConfidence,
                "moving target confidence passes acceptance threshold");
    }

    for (int miss = 0; miss < config.maxCoastFrames; ++miss) {
        cv::Mat frame = syntheticFrame(target, 100 + miss, false);
        timestampNs += 33333333;
        const TrackResult result = tracker.process(frame, timestampNs);
        require(result.status == TrackStatus::Coasting,
                "missing target uses inertial coasting before lost");
    }

    cv::Mat missing = syntheticFrame(target, 200, false);
    timestampNs += 33333333;
    const TrackResult lost = tracker.process(missing, timestampNs);
    require(lost.status == TrackStatus::Lost,
            "coasting limit transitions to lost");
}

void testStationaryTarget()
{
    TargetTracker tracker;
    TrackConfig config;
    config.acceptConfidence = 0.50;
    tracker.setConfig(config);

    cv::Rect target(145, 92, 28, 28);
    cv::Mat first = syntheticFrame(target, 20, true);
    require(tracker.initialize(first, cv::Rect2f(target), 0),
            "stationary target initialization");

    qint64 timestampNs = 0;
    bool sawNeutralMotion = false;
    const cv::Mat stationaryFrame = syntheticFrame(target, 20, true);
    for (int frameIndex = 0; frameIndex < 12; ++frameIndex) {
        cv::Mat frame = stationaryFrame.clone();
        timestampNs += 33333333;
        const TrackResult result = tracker.process(frame, timestampNs);
        require(result.status == TrackStatus::Tracking,
                "stationary target is not rejected by motion gate");
        require(centerError(result, target) <= 2.0f,
                "stationary target center remains stable");
        if (std::fabs(result.motionSupport - 0.5f) < 0.01f) {
            sawNeutralMotion = true;
        }
    }
    if (!sawNeutralMotion) {
        std::cerr << "stationary target never produced neutral motion support\n";
        require(false, "zero local motion is represented by neutral support");
    }
}

void testFastCameraJumpRecovery()
{
    TargetTracker tracker;
    cv::Rect initialTarget(68, 104, 26, 26);
    cv::Mat first = syntheticFrame(initialTarget, 40, true);
    require(tracker.initialize(first, cv::Rect2f(initialTarget), 0),
            "fast-camera target initialization");

    // 模拟镜头连续快速摇动，每帧造成约 75 像素位移，远大于常规搜索窗。
    for (int jumpIndex = 0; jumpIndex < 3; ++jumpIndex) {
        cv::Rect jumpedTarget(143 + jumpIndex * 75, 104, 26, 26);
        cv::Mat jumped = syntheticFrame(
                    jumpedTarget, 41 + jumpIndex, true);
        const TrackResult result = tracker.process(
                    jumped, static_cast<qint64>(jumpIndex + 1) * 33333333);
        require(result.status == TrackStatus::Tracking,
                "expanded recovery search reacquires fast camera jump");
        const float error = centerError(result, jumpedTarget);
        if (error > 5.0f) {
            std::cerr << "jump " << jumpIndex
                      << " result=(" << result.center.x << ","
                      << result.center.y << ") error=" << error
                      << " appearance=" << result.appearance
                      << " anchor=" << result.anchorScore
                      << " confidence=" << result.confidence << '\n';
            require(false,
                    "recovered target remains on the original target center");
        }
        require(!result.templateUpdated,
                "recovery frame does not overwrite the current template");
    }
}

void testMotionAssistParametersAndRecentering()
{
    TargetTracker tracker;
    TrackConfig config = tracker.config();
    require(config.motionAssistIntervalFrames == 6,
            "motion assist defaults to every 6 frames");
    require(std::fabs(config.motionAssistWeight - 0.30) < 1.0e-9,
            "motion assist default weight is 0.30");

    cv::Rect selectedArea(50, 40, 64, 48);
    cv::Rect car(60, 58, 8, 8);
    const cv::Mat background = syntheticFrame(car, 70, false);
    cv::Mat first = background.clone();
    drawSyntheticTarget(first, car);
    require(tracker.initialize(first, cv::Rect2f(selectedArea), 0),
            "motion-assist initialization");

    bool sawAssist = false;
    float latestCenterX = selectedArea.x + selectedArea.width * 0.5f;
    for (int frameIndex = 1; frameIndex <= 9; ++frameIndex) {
        car.x = 60 + frameIndex * 2;
        cv::Mat frame = background.clone();
        drawSyntheticTarget(frame, car);
        const TrackResult result = tracker.process(
                    frame, static_cast<qint64>(frameIndex) * 33333333);
        require(result.status == TrackStatus::Tracking,
                "slow inner-box target remains tracked");
        sawAssist = sawAssist || result.motionAssisted;
        latestCenterX = result.center.x;
    }

    require(sawAssist, "motion assist executes on its configured interval");
    const float initialCenterX =
            selectedArea.x + selectedArea.width * 0.5f;
    const float targetDisplacementX =
            2.0f * 9.0f;
    require(std::fabs(latestCenterX
                      - (initialCenterX + targetDisplacementX)) <= 10.0f,
            "motion-assisted search follows target displacement without "
            "rewriting the box center to the motion center");
}

void testNearStationaryProbeReacquiresAndRecenters()
{
    TargetTracker tracker;
    TrackConfig config;
    config.motionAssistIntervalFrames = 0;
    config.nearStationaryTriggerFrames = 2;
    config.nearStationaryProbeSizePx = 96;
    config.nearStationaryMaxRecenterPx = 12;
    tracker.setConfig(config);

    const cv::Rect selectedArea(85, 75, 64, 48);
    cv::Rect target(96, 94, 10, 10);
    const cv::Mat background = similarStaticBackground();
    cv::Mat first = background.clone();
    drawSimilarTarget(first, target);
    require(tracker.initialize(first, cv::Rect2f(selectedArea), 0),
            "near-stationary probe initialization");

    bool sawMotionReacquisition = false;
    qint64 timestampNs = 0;
    for (int frameIndex = 1; frameIndex <= 15; ++frameIndex) {
        target.x = 96 + frameIndex * 2;
        cv::Mat frame = background.clone();
        drawSimilarTarget(frame, target);
        timestampNs += 33333333;
        const TrackResult result = tracker.process(frame, timestampNs);
        require(result.status == TrackStatus::Tracking,
                "similar-background moving target remains tracked");

        if (result.motionAssisted) {
            sawMotionReacquisition = true;
            const float expectedX = target.x + target.width * 0.5f;
            const float expectedY = target.y + target.height * 0.5f;
            const float boxCenterX =
                    result.box.x + result.box.width * 0.5f;
            const float boxCenterY =
                    result.box.y + result.box.height * 0.5f;
            require(std::fabs(result.center.x - expectedX) <= 3.0f
                    && std::fabs(result.center.y - expectedY) <= 3.0f,
                    "near-stationary probe reacquires moving target center");
            require(std::fabs(boxCenterX - result.center.x) <= 0.01f
                    && std::fabs(boxCenterY - result.center.y) <= 0.01f,
                    "tracking box is centered on the reacquired target");
        }
    }

    require(sawMotionReacquisition,
            "near-stationary motion probe reacquires a similar-color target");
}

void testNearStationaryLargeJumpWaitsForConfirmation()
{
    TargetTracker tracker;
    TrackConfig config;
    config.motionAssistIntervalFrames = 0;
    config.nearStationaryTriggerFrames = 2;
    config.nearStationaryProbeSizePx = 96;
    config.nearStationaryMaxDisplacementPx = 1.5;
    config.nearStationaryMaxVelocityPxPerSec = 30.0;
    config.nearStationaryMaxRecenterPx = 2;
    tracker.setConfig(config);

    const cv::Rect selectedArea(85, 75, 64, 48);
    cv::Rect target(96, 94, 10, 10);
    const cv::Mat background = similarStaticBackground();
    cv::Mat first = background.clone();
    drawSimilarTarget(first, target);
    require(tracker.initialize(first, cv::Rect2f(selectedArea), 0),
            "large-jump rejection initialization");

    qint64 timestampNs = 0;
    bool sawRejectedMotion = false;
    for (int frameIndex = 1; frameIndex <= 3; ++frameIndex) {
        target.x = 96 + frameIndex * 4;
        cv::Mat frame = background.clone();
        drawSimilarTarget(frame, target);
        timestampNs += 33333333;
        const TrackResult result = tracker.process(frame, timestampNs);
        require(result.status == TrackStatus::Tracking,
                "large motion jump keeps normal tracking active");
        sawRejectedMotion = sawRejectedMotion
                || result.motionJumpRejected;
        if (result.motionJumpRejected) {
            require(!result.motionAssisted,
                    "unconfirmed motion jump does not recenter the box");
        }
    }
    require(sawRejectedMotion,
            "unconfirmed large motion jump is rejected");
}

void testNearStationarySustainedMotionResumesTracking()
{
    TargetTracker tracker;
    TrackConfig config;
    config.motionAssistIntervalFrames = 0;
    config.nearStationaryTriggerFrames = 2;
    config.nearStationaryProbeSizePx = 96;
    config.nearStationaryMaxDisplacementPx = 1.5;
    config.nearStationaryMaxVelocityPxPerSec = 30.0;
    config.nearStationaryMaxRecenterPx = 4;
    config.nearStationaryLargeJumpConfirmFrames = 2;
    config.nearStationaryMotionHoldFrames = 6;
    tracker.setConfig(config);

    const cv::Rect selectedArea(85, 75, 64, 48);
    cv::Rect target(96, 94, 10, 10);
    const cv::Mat background = similarStaticBackground();
    cv::Mat first = background.clone();
    drawSimilarTarget(first, target);
    require(tracker.initialize(first, cv::Rect2f(selectedArea), 0),
            "sustained-motion initialization");

    bool sawRejectedMotion = false;
    bool sawMotionReacquisition = false;
    int motionAssistCount = 0;
    cv::Point2f previousCenter(
                selectedArea.x + selectedArea.width * 0.5f,
                selectedArea.y + selectedArea.height * 0.5f);
    qint64 timestampNs = 0;
    for (int frameIndex = 1; frameIndex <= 20; ++frameIndex) {
        target.x = 96 + frameIndex * 4;
        cv::Mat frame = background.clone();
        drawSimilarTarget(frame, target);
        timestampNs += 33333333;
        const TrackResult result = tracker.process(frame, timestampNs);
        require(result.status == TrackStatus::Tracking,
                "sustained same-color motion remains tracked");
        sawRejectedMotion = sawRejectedMotion
                || result.motionJumpRejected;
        sawMotionReacquisition = sawMotionReacquisition
                || result.motionAssisted;
        if (result.motionAssisted) {
            ++motionAssistCount;
            require(cv::norm(result.center - previousCenter)
                    <= config.nearStationaryMaxRecenterPx + 1.0f,
                    "confirmed motion assist respects the recenter limit");
        }
        previousCenter = result.center;
    }
    require(sawRejectedMotion,
            "single large motion jump is still rate limited");
    require(sawMotionReacquisition,
            "confirmed large motion resumes same-color tracking");
    require(motionAssistCount >= 2,
            "sustained motion keeps the motion probe active after recentering");
}

void testInvalidInitialization()
{
    TargetTracker tracker;
    cv::Mat gray(120, 160, CV_8UC1, cv::Scalar(80));
    require(!tracker.initialize(gray, cv::Rect2f(2, 2, 5, 5), 0),
            "too-small target is rejected");
    require(tracker.status() == TrackStatus::Idle,
            "failed initialization leaves tracker idle");
}

} // namespace

int main()
{
    testMovingTarget();
    testStationaryTarget();
    testFastCameraJumpRecovery();
    testMotionAssistParametersAndRecentering();
    testNearStationaryProbeReacquiresAndRecenters();
    testNearStationaryLargeJumpWaitsForConfirmation();
    testNearStationarySustainedMotionResumesTracking();
    testInvalidInitialization();
    std::cout << "template_tracker_selftest: PASS\n";
    return 0;
}
