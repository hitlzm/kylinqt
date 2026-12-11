#include "opencv/kcftracker.h"
#include "opencv/targettracker.h"
#include "opencv/trackingboxdisplayfilter.h"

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

// 生成一块比显示画面更大的纹理场景，用于模拟镜头/背景平移。
cv::Mat texturedScene(int width, int height, int seed)
{
    cv::Mat scene(height, width, CV_8UC1);
    cv::RNG rng(seed);
    rng.fill(scene, cv::RNG::NORMAL, 92.0, 10.0);
    for (int index = 0; index < 36; ++index) {
        const int x = rng.uniform(0, width);
        const int y = rng.uniform(0, height);
        const int w = rng.uniform(8, 46);
        const int h = rng.uniform(8, 46);
        const int value = rng.uniform(36, 214);
        cv::rectangle(scene, cv::Rect(x, y, w, h), cv::Scalar(value),
                      rng.uniform(1, 3));
    }
    cv::GaussianBlur(scene, scene, cv::Size(3, 3), 0.6);
    return scene;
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

TrackResult trackedBox(float centerX, float centerY,
                       float width = 20.0f, float height = 20.0f)
{
    TrackResult result;
    result.status = TrackStatus::Tracking;
    result.center = cv::Point2f(centerX, centerY);
    result.box = cv::Rect2f(centerX - width * 0.5f,
                            centerY - height * 0.5f,
                            width, height);
    result.confidence = 0.9f;
    return result;
}

void require(bool condition, const char *message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

void testCoastingRecoveryVelocityInterval()
{
    TargetTracker tracker;
    TrackConfig config;
    config.enableKcf = false;
    config.enableMotionGate = false;
    config.motionAssistIntervalFrames = 0;
    tracker.setConfig(config);
    cv::Rect target(80, 100, 24, 24);
    const cv::Mat background = texturedScene(320, 240, 0x7193);
    cv::Mat frame = background.clone();
    drawSyntheticTarget(frame, target);
    qint64 timestamp = 1000000000;
    require(tracker.initialize(frame, target, timestamp), "velocity interval initialization");
    for (int i = 0; i < 10; ++i) {
        timestamp += 100000000;
        require(tracker.process(frame, timestamp).status == TrackStatus::Tracking,
                "stationary target remains tracked");
    }
    for (int i = 0; i < 5; ++i) {
        timestamp += 100000000;
        require(tracker.process(background, timestamp).status == TrackStatus::Coasting,
                "missing target enters coasting");
    }
    target.x += 6;
    frame = background.clone();
    drawSyntheticTarget(frame, target);
    timestamp += 100000000;
    const TrackResult recovered = tracker.process(frame, timestamp);
    require(recovered.status == TrackStatus::Tracking,
            "nearby target recovers after coasting");
    require(recovered.velocity.x > 0.0f && recovered.velocity.x < 14.0f,
            "recovered velocity uses entire interval between measurements");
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

    float previousCoastX = 0.0f;
    for (int miss = 0; miss < config.maxCoastFrames; ++miss) {
        cv::Mat frame = syntheticFrame(target, 100 + miss, false);
        timestampNs += 33333333;
        const TrackResult result = tracker.process(frame, timestampNs);
        if (result.status != TrackStatus::Coasting) {
            std::cerr << "coast miss " << miss
                      << " status="
                      << TargetTracker::statusName(result.status)
                      << " center=(" << result.center.x << ","
                      << result.center.y << ")"
                      << " confidence=" << result.confidence
                      << " appearance=" << result.appearance
                      << " anchor=" << result.anchorScore
                      << " kcf=" << result.appearanceFromKcf
                      << " kcfPsr=" << result.kcfPsr
                      << " kcfAnchorPsr=" << result.kcfAnchorPsr
                      << '\n';
        }
        require(result.status == TrackStatus::Coasting,
                "missing target uses inertial coasting before lost");
        if (miss > 0) {
            require(result.center.x > previousCoastX + 0.5f,
                    "coasting prediction advances across consecutive misses");
        }
        previousCoastX = result.center.x;
    }

    cv::Mat missing = syntheticFrame(target, 200, false);
    timestampNs += 33333333;
    const TrackResult lost = tracker.process(missing, timestampNs);
    require(lost.status == TrackStatus::Lost,
            "coasting limit transitions to lost");
}

void testFastTargetStartupRecovery()
{
    TargetTracker tracker;
    TrackConfig config;
    config.motionAssistIntervalFrames = 0;
    tracker.setConfig(config);

    const cv::Rect initialTarget(30, 100, 20, 20);
    const cv::Mat background = syntheticFrame(initialTarget, 321, false);
    cv::Mat first = background.clone();
    drawSyntheticTarget(first, initialTarget);
    require(tracker.initialize(first, cv::Rect2f(initialTarget), 0),
            "fast-startup target initialization");

    qint64 timestampNs = 0;
    bool recovered = false;
    for (int frameIndex = 1; frameIndex <= 8; ++frameIndex) {
        cv::Rect target(30 + frameIndex * 30, 100, 20, 20);
        cv::Mat frame = background.clone();
        drawSyntheticTarget(frame, target);
        timestampNs += 33333333;
        const TrackResult result = tracker.process(frame, timestampNs);

        if (frameIndex == 1) {
            require(result.status == TrackStatus::Coasting,
                    "first fast candidate requires confirmation");
            continue;
        }

        if (result.status != TrackStatus::Tracking) {
            std::cerr << "fast-startup frame " << frameIndex
                      << " status=" << TargetTracker::statusName(result.status)
                      << " target=(" << target.x + target.width * 0.5f
                      << "," << target.y + target.height * 0.5f << ")"
                      << " result=(" << result.center.x << ","
                      << result.center.y << ")"
                      << " confidence=" << result.confidence
                      << " appearance=" << result.appearance
                      << " anchor=" << result.anchorScore
                      << " normalJumpReject="
                      << result.normalMatchJumpRejected
                      << " recoveryJumpReject="
                      << result.recoveryJumpRejected << '\n';
        }
        require(result.status == TrackStatus::Tracking,
                "fast target recovers after two consistent candidates");
        require(centerError(result, target) <= 6.0f,
                "fast recovered box stays aligned with the moving target");
        recovered = true;
    }
    require(recovered, "fast target produces a recovered tracking result");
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
    TrackConfig config;
    config.recoverySearchMarginPx = 200;
    config.recoveryLargeJumpPx = 24;
    config.recoveryLargeJumpMinMotionSupport = 0.20;
    config.recoveryDirectionConsistencyCosine = 0.80;
    tracker.setConfig(config);

    cv::Rect initialTarget(68, 104, 26, 26);
    const cv::Mat background = syntheticFrame(initialTarget, 40, false);
    cv::Mat first = background.clone();
    drawSyntheticTarget(first, initialTarget);
    require(tracker.initialize(first, cv::Rect2f(initialTarget), 0),
            "fast-camera target initialization");

    bool sawDeferredRecovery = false;
    bool sawConfirmedRecovery = false;
    for (int jumpIndex = 0; jumpIndex < 4; ++jumpIndex) {
        const int targetCenterX = 151 + jumpIndex * 30;
        const cv::Rect jumpedTarget(
                    targetCenterX - 13, 104, 26, 26);
        cv::Mat jumped = background.clone();
        drawSyntheticTarget(jumped, jumpedTarget);
        const TrackResult result = tracker.process(
                    jumped,
                    static_cast<qint64>(jumpIndex + 1) * 33333333);
        require(result.status == TrackStatus::Tracking
                || result.status == TrackStatus::Coasting,
                "large recovery remains in a safe tracking state");

        if (jumpIndex == 0) {
            sawDeferredRecovery = result.recoveryJumpRejected;
            require(result.status == TrackStatus::Coasting,
                    "first large recovery candidate is deferred");
        }
        if (jumpIndex > 0) {
            const float expectedCenterX = targetCenterX;
            if (std::fabs(result.center.x - expectedCenterX) <= 6.0f) {
                sawConfirmedRecovery = true;
            }
        }
        require(!result.templateUpdated,
                "recovery chase does not overwrite the current template");
    }

    require(sawDeferredRecovery,
            "large recovery requires direction confirmation");
    require(sawConfirmedRecovery,
            "confirmed fast motion catches the full candidate position");
}

void testRecoveryRejectsWeakReverseCandidate()
{
    TargetTracker tracker;
    TrackConfig config;
    config.enableMotionGate = false;
    config.maxCoastFrames = 3;
    tracker.setConfig(config);

    cv::Rect movingTarget(80, 100, 24, 24);
    const cv::Mat background = syntheticFrame(movingTarget, 500, false);
    cv::Mat first = background.clone();
    drawSyntheticTarget(first, movingTarget);
    require(tracker.initialize(first, cv::Rect2f(movingTarget), 0),
            "reverse-recovery initialization");

    qint64 timestampNs = 0;
    for (int frameIndex = 1; frameIndex <= 6; ++frameIndex) {
        movingTarget.x = 80 + frameIndex * 6;
        cv::Mat frame = background.clone();
        drawSyntheticTarget(frame, movingTarget);
        timestampNs += 33333333;
        const TrackResult result = tracker.process(frame, timestampNs);
        require(result.status == TrackStatus::Tracking,
                "forward target establishes motion direction");
    }

    const cv::Rect reverseTarget(35, 100, 24, 24);
    cv::Mat reverseFrame = background.clone();
    drawSyntheticTarget(reverseFrame, reverseTarget);
    timestampNs += 33333333;
    const TrackResult result = tracker.process(reverseFrame, timestampNs);
    require(result.recoveryDirectionRejected,
            "weak reverse recovery candidate is rejected");
    require(result.status == TrackStatus::Coasting,
            "rejected reverse recovery falls back to Kalman prediction");
    require(result.center.x > movingTarget.x,
            "Kalman fallback keeps the original motion direction");
}

void testRecoveryRejectsUnsupportedLargeJump()
{
    TargetTracker tracker;
    TrackConfig config;
    config.enableMotionGate = false;
    config.maxCoastFrames = 3;
    config.recoveryLargeJumpPx = 40.0;
    tracker.setConfig(config);

    const cv::Rect initialTarget(70, 100, 24, 24);
    const cv::Mat background = syntheticFrame(initialTarget, 700, false);
    cv::Mat first = background.clone();
    drawSyntheticTarget(first, initialTarget);
    require(tracker.initialize(first, cv::Rect2f(initialTarget), 0),
            "unsupported-large-jump initialization");

    const cv::Rect jumpedTarget(145, 100, 24, 24);
    cv::Mat jumped = background.clone();
    drawSyntheticTarget(jumped, jumpedTarget);
    const TrackResult result = tracker.process(jumped, 33333333);
    require(result.recoveryJumpRejected,
            "large recovery without motion evidence is rejected");
    require(result.status == TrackStatus::Coasting,
            "unsafe large recovery falls back to Kalman prediction");
    require(result.center.x < jumpedTarget.x,
            "unsafe recovery does not jump to the distant candidate");
}

void testMotionAssistParametersAndRecentering()
{
    TargetTracker tracker;
    TrackConfig config = tracker.config();
    require(config.motionAssistIntervalFrames == 6,
            "motion assist defaults to every 6 frames");
    require(config.fineSearchRadiusPx == 10,
            "fine search defaults to a 10 px peak neighborhood");
    require(std::fabs(config.maxPeakToSecondPeakRatio - 0.85) < 1.0e-9,
            "peak ambiguity ratio defaults to 0.85");
    require(std::fabs(config.motionAssistWeight - 0.30) < 1.0e-9,
            "motion assist default weight is 0.30");
    require(std::fabs(config.appearanceScoreWeight - 0.40) < 1.0e-9,
            "template score weight defaults to 0.40");
    require(std::fabs(config.kcfActiveTemplateWeight - 0.30) < 1.0e-9
            && std::fabs(config.kcfActiveKcfWeight - 0.30) < 1.0e-9
            && std::fabs(config.kcfActivePredictionWeight - 0.25) < 1.0e-9
            && std::fabs(config.kcfActiveMotionWeight - 0.15) < 1.0e-9,
            "KCF-active score weights default to 0.30/0.30/0.25/0.15");
    require(std::fabs(config.predictionScoreWeight - 0.35) < 1.0e-9,
            "prediction score weight defaults to 0.35");
    require(std::fabs(config.motionScoreWeight - 0.25) < 1.0e-9,
            "motion score weight defaults to 0.25");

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
        if (result.status != TrackStatus::Tracking) {
            std::cerr << "near-stationary frame " << frameIndex
                      << " status="
                      << TargetTracker::statusName(result.status)
                      << " center=(" << result.center.x << ","
                      << result.center.y << ")"
                      << " target=(" << target.x + 5 << ","
                      << target.y + 5 << ")"
                      << " confidence=" << result.confidence
                      << " appearance=" << result.appearance
                      << " anchor=" << result.anchorScore
                      << " kcf=" << result.appearanceFromKcf
                      << " psr=" << result.kcfPsr
                      << " apsr=" << result.kcfAnchorPsr
                      << " motionAssist=" << result.motionAssisted
                      << " motionJumpReject="
                      << result.motionJumpRejected << '\n';
        }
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
        if (result.status != TrackStatus::Tracking) {
            std::cerr << "large-jump frame " << frameIndex
                      << " status=" << TargetTracker::statusName(result.status)
                      << " confidence=" << result.confidence
                      << " appearance=" << result.appearance
                      << " anchor=" << result.anchorScore
                      << " peakUniqueness=" << result.peakUniqueness
                      << " normalJumpReject="
                      << result.normalMatchJumpRejected
                      << " recoveryJumpReject="
                      << result.recoveryJumpRejected << '\n';
        }
        require(result.status == TrackStatus::Tracking
                || result.status == TrackStatus::Coasting,
                "ambiguous large motion remains in a safe tracking state");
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
        require(result.status == TrackStatus::Tracking
                || result.status == TrackStatus::Coasting,
                "sustained same-color motion avoids an ambiguous match");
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

void testKcfTranslationEstimate()
{
    const cv::Rect target(120, 90, 26, 22);
    const cv::Mat background = syntheticFrame(target, 42, false);
    cv::Mat first = background.clone();
    drawSyntheticTarget(first, target);

    KcfTracker kcf;
    const KcfConfig config;
    require(kcf.initialize(first, cv::Rect2f(target), config),
            "KCF initializes on a textured target");

    cv::Rect moved = target;
    moved.x += 6;
    moved.y -= 4;
    cv::Mat next = background.clone();
    drawSyntheticTarget(next, moved);

    const cv::Point2f searchCenter(
                target.x + target.width * 0.5f,
                target.y + target.height * 0.5f);
    const KcfResult result = kcf.detect(next, searchCenter);
    require(result.valid, "KCF reports a valid response peak");
    const cv::Point2f expected(
                moved.x + moved.width * 0.5f,
                moved.y + moved.height * 0.5f);
    const float error = cv::norm(result.center - expected);
    if (error > 2.0f) {
        std::cerr << "KCF translation expected=(" << expected.x << ","
                  << expected.y << ") detected=(" << result.center.x
                  << "," << result.center.y << ") psr=" << result.psr
                  << '\n';
    }
    require(error <= 2.0f, "KCF estimates the subpixel translation");

    require(kcf.updateModel(next, result.center),
            "KCF model update succeeds");
    const KcfResult repeated = kcf.detect(next, result.center);
    require(repeated.valid
            && cv::norm(repeated.center - expected) <= 2.0f,
            "KCF remains locked after a model update");
}

void testKcfMaintainsTrackingThroughBackgroundPanAndGain()
{
    TargetTracker tracker;
    TrackConfig config;
    config.maxCoastFrames = 8;
    tracker.setConfig(config);

    const cv::Mat scene = texturedScene(520, 380, 0x5A5A);
    const cv::Point targetSceneCenter(240, 190);
    const cv::Size targetSize(26, 26);

    const auto frameAt = [&](int frameIndex, cv::Rect *targetRect) {
        const int panX = 3 * frameIndex;
        const cv::Point sceneCenter(targetSceneCenter.x + 2 * frameIndex,
                                    targetSceneCenter.y);
        const cv::Rect sceneTarget(
                    sceneCenter.x - targetSize.width / 2,
                    sceneCenter.y - targetSize.height / 2,
                    targetSize.width, targetSize.height);
        cv::Mat sceneFrame = scene.clone();
        drawSyntheticTarget(sceneFrame, sceneTarget);
        cv::Mat frame = sceneFrame(
                    cv::Rect(panX, 0, 320, 240)).clone();
        // 逐帧压暗模拟曝光/光照变化；灰度 SSD 的锚点相似度和代价分
        // 会随增益下降，而 HOG 特征的单元归一化对此不敏感。
        const double gain = std::pow(0.9, frameIndex);
        frame.convertTo(frame, CV_8UC1, gain, 0.0);
        *targetRect = cv::Rect(sceneTarget.x - panX, sceneTarget.y,
                               sceneTarget.width, sceneTarget.height);
        return frame;
    };

    cv::Rect targetRect;
    cv::Mat first = frameAt(0, &targetRect);
    require(tracker.initialize(first, cv::Rect2f(targetRect), 0),
            "background-pan initialization");

    bool kcfTookOver = false;
    qint64 timestampNs = 0;
    for (int frameIndex = 1; frameIndex <= 18; ++frameIndex) {
        cv::Mat frame = frameAt(frameIndex, &targetRect);
        timestampNs += 33333333;
        const TrackResult result = tracker.process(frame, timestampNs);
        if (result.status != TrackStatus::Tracking) {
            std::cerr << "background-pan frame " << frameIndex
                      << " status="
                      << TargetTracker::statusName(result.status)
                      << " center=(" << result.center.x << ","
                      << result.center.y << ")"
                      << " target=("
                      << targetRect.x + targetRect.width * 0.5f << ","
                      << targetRect.y + targetRect.height * 0.5f << ")"
                      << " confidence=" << result.confidence
                      << " appearance=" << result.appearance
                      << " anchor=" << result.anchorScore
                      << " kcf=" << result.appearanceFromKcf
                      << " psr=" << result.kcfPsr << '\n';
        }
        require(result.status == TrackStatus::Tracking,
                "background pan keeps the target tracked");
        require(centerError(result, targetRect) <= 7.0f,
                "background pan keeps the target centered");
        kcfTookOver = kcfTookOver || result.appearanceFromKcf;
    }
    require(kcfTookOver,
            "KCF takes over when SSD anchor confirmation degrades");
}

void testBackgroundCompensationWithIndependentTargetMotion()
{
    TargetTracker tracker;
    TrackConfig config;
    config.enableBackgroundMotionCompensation = true;
    tracker.setConfig(config);

    const cv::Mat scene = texturedScene(480, 360, 0x7312);
    const auto makeFrame = [&](int index, cv::Rect *target) {
        const int panX = 3 * index;
        const int panY = 2 * index;
        // 相机与目标均运动：目标相对背景向右移动 5 像素/帧。
        *target = cv::Rect(125 + 5 * index - panX,
                           100 + index - panY, 24, 24);
        cv::Mat frame = scene(cv::Rect(panX, panY, 320, 240)).clone();
        drawSyntheticTarget(frame, *target);
        return frame;
    };

    cv::Rect target;
    cv::Mat first = makeFrame(0, &target);
    require(tracker.initialize(first, cv::Rect2f(target), 0),
            "independent motion initialization");
    int reliableFrames = 0;
    for (int index = 1; index <= 12; ++index) {
        const cv::Mat frame = makeFrame(index, &target);
        const TrackResult result = tracker.process(
                    frame, static_cast<qint64>(index) * 33333333);
        reliableFrames += result.backgroundMotionReliable ? 1 : 0;
        require(result.status == TrackStatus::Tracking,
                "independent target stays tracked during background pan");
        require(centerError(result, target) <= 6.0f,
                "compensated tracking follows the independently moving target");
    }
    require(reliableFrames >= 10,
            "textured translated background yields reliable estimates");
}

void testUnreliableBackgroundMotionFallsBackSafely()
{
    TargetTracker tracker;
    TrackConfig config;
    config.enableBackgroundMotionCompensation = true;
    tracker.setConfig(config);

    const cv::Rect target(140, 100, 24, 24);
    cv::Mat frame(240, 320, CV_8UC1, cv::Scalar(80));
    drawSyntheticTarget(frame, target);
    require(tracker.initialize(frame, cv::Rect2f(target), 0),
            "textureless background initialization");
    for (int index = 1; index <= 4; ++index) {
        const TrackResult result = tracker.process(
                    frame, static_cast<qint64>(index) * 33333333);
        require(!result.backgroundMotionReliable,
                "textureless background is not considered a reliable estimate");
        require(std::fabs(result.motionSupport - 0.5f) < 0.01f,
                "unreliable registration gives neutral motion support");
        require(!result.templateUpdated,
                "unreliable registration freezes appearance template updates");
        require(result.status == TrackStatus::Tracking
                && centerError(result, target) <= 3.0f,
                "appearance tracking remains usable without background features");
    }
}

void testKcfPredictionPriorSuppressesBackgroundDistractor()
{
    const cv::Rect target(120, 90, 26, 22);
    const cv::Mat background = syntheticFrame(target, 77, false);
    cv::Mat first = background.clone();
    drawSyntheticTarget(first, target);

    KcfTracker kcf;
    const KcfConfig config;
    require(kcf.initialize(first, cv::Rect2f(target), config),
            "prediction-prior KCF initialization");

    // 真目标小幅移动；同时在预测路径旁边放一个与初始模板完全相同的
    // 背景干扰物。没有位置先验时，完全相同的干扰物更容易取得高响应。
    cv::Rect trueTarget = target;
    trueTarget.x += 6;
    trueTarget.y -= 2;
    cv::Rect distractor = target;
    distractor.x += 20;
    cv::Mat next = background.clone();
    drawSyntheticTarget(next, trueTarget);
    drawSyntheticTarget(next, distractor);

    const cv::Point2f searchCenter(
                target.x + target.width * 0.5f,
                target.y + target.height * 0.5f);
    const KcfResult result = kcf.detect(next, searchCenter);
    require(result.valid, "prediction-prior target detected");
    const cv::Point2f expected(
                trueTarget.x + trueTarget.width * 0.5f,
                trueTarget.y + trueTarget.height * 0.5f);
    const cv::Point2f distractorCenter(
                distractor.x + distractor.width * 0.5f,
                distractor.y + distractor.height * 0.5f);
    const float error = cv::norm(result.center - expected);
    const float distractorError = cv::norm(
                result.center - distractorCenter);
    if (error > 4.0f || distractorError <= error + 6.0f) {
        std::cerr << "prediction-prior expected=(" << expected.x << ","
                  << expected.y << ") detected=(" << result.center.x
                  << "," << result.center.y << ") distractor=("
                  << distractorCenter.x << "," << distractorCenter.y
                  << ") psr=" << result.psr << '\n';
    }
    require(error <= 4.0f && distractorError > error + 6.0f,
            "prediction prior keeps KCF off a background distractor");
}

void testCoastingSearchScalesWithSelectionBox()
{
    TargetTracker tracker;
    TrackConfig config;
    config.maxCoastFrames = 8;
    tracker.setConfig(config);

    const cv::Mat background = texturedScene(640, 480, 0x77AA);
    cv::Rect target(168, 208, 64, 64);
    cv::Mat first = background.clone();
    drawSyntheticTarget(first, target);
    require(tracker.initialize(first, cv::Rect2f(target), 0),
            "coasting-range initialization");

    qint64 timestampNs = 0;
    for (int frameIndex = 1; frameIndex <= 3; ++frameIndex) {
        target.x += 4;
        cv::Mat frame = background.clone();
        drawSyntheticTarget(frame, target);
        timestampNs += 33333333;
        const TrackResult result = tracker.process(frame, timestampNs);
        require(result.status == TrackStatus::Tracking,
                "coasting-range target starts tracked");
    }

    for (int miss = 0; miss < 2; ++miss) {
        timestampNs += 33333333;
        const TrackResult result = tracker.process(
                    background.clone(), timestampNs);
        require(result.status == TrackStatus::Coasting,
                "coasting-range uses prediction while target is missing");
    }

    // 目标在预测位置前方约 2 倍选框长边处重新出现，并继续同向运动。
    // 常规 40 px 搜索和 96 px 恢复窗都覆盖不到，必须依赖按选框尺寸
    // 放大的丢帧搜索半径。
    target.x = target.x + 130;
    bool recovered = false;
    for (int frameIndex = 0; frameIndex < 4; ++frameIndex) {
        cv::Mat frame = background.clone();
        drawSyntheticTarget(frame, target);
        timestampNs += 33333333;
        const TrackResult result = tracker.process(frame, timestampNs);
        if (result.status == TrackStatus::Tracking
                && centerError(result, target) <= 8.0f) {
            recovered = true;
            break;
        }
        target.x += 6;
    }
    require(recovered,
            "coasting search range scales with the selection box size");
}

// A slow target can take several seconds to emerge from an occluder.
void testLongOcclusionRecovery()
{
    TargetTracker tracker;
    TrackConfig config;
    config.enableKcf = false;
    tracker.setConfig(config);
    const cv::Mat background = texturedScene(320, 240, 0x2867);
    cv::Rect target(65, 95, 24, 24);
    cv::Mat first = background.clone();
    drawSyntheticTarget(first, target);
    require(tracker.initialize(first, cv::Rect2f(target), 1),
            "long occlusion initialization");
    qint64 timestamp = 1;
    const cv::Rect occluder(55, 85, 70, 45);
    for (int i = 0; i < 90; ++i) {
        cv::Mat frame = background.clone();
        cv::Rect hidden = target;
        hidden.x += (36 * i) / 90;
        drawSyntheticTarget(frame, hidden);
        cv::rectangle(frame, occluder, cv::Scalar(24), cv::FILLED);
        timestamp += 33333333;
        const TrackResult missing = tracker.process(frame, timestamp);
        require(missing.status == TrackStatus::Coasting,
                "long occlusion remains eligible for recovery");
    }
    target.x = occluder.x + occluder.width;
    bool recovered = false;
    for (int i = 0; i < 8; ++i) {
        cv::Mat frame = background.clone();
        drawSyntheticTarget(frame, target);
        cv::rectangle(frame, occluder, cv::Scalar(24), cv::FILLED);
        timestamp += 33333333;
        const TrackResult result = tracker.process(frame, timestamp);
        if (result.status == TrackStatus::Tracking && centerError(result, target) <= 8.0f) {
            recovered = true;
            break;
        }
        ++target.x;
    }
    require(recovered, "slow target is reacquired after long occlusion");
}

// A distant candidate must enter recovery confirmation, even when it moves
// less than two pixels per frame or stops after emerging from an occlusion.
void testSlowAndStationaryDistantRecovery()
{
    for (bool motionGate : {false, true}) {
    for (int step : {0, 1, 5}) {
        TargetTracker tracker;
        TrackConfig config;
        config.enableMotionGate = motionGate;
        config.motionAssistIntervalFrames = 1;
        config.enableKcf = false;
        config.maxCoastFrames = 20;
        tracker.setConfig(config);
        const cv::Mat background = texturedScene(320, 240, 0x2867);
        cv::Rect target(65, 95, 24, 24);
        cv::Mat first = background.clone();
        drawSyntheticTarget(first, target);
        require(tracker.initialize(first, cv::Rect2f(target), 1),
                "distant recovery initialization");
        qint64 timestamp = 1;
        for (int i = 0; i < 3; ++i) {
            timestamp += 33333333;
            const TrackResult missing = tracker.process(background, timestamp);
            require(missing.status == TrackStatus::Coasting,
                    "distant recovery target is actually missing");
        }
        target.x += 60;
        bool rejectedFirst = false;
        bool recovered = false;
        for (int i = 0; i < 8; ++i) {
            cv::Mat frame = background.clone();
            drawSyntheticTarget(frame, target);
            timestamp += 33333333;
            const TrackResult result = tracker.process(frame, timestamp);
            if (i == 0) {
                rejectedFirst = result.recoveryJumpRejected
                        && result.status == TrackStatus::Coasting;
            }
            if (result.status == TrackStatus::Tracking
                    && centerError(result, target) <= 8.0f) {
                recovered = true;
                break;
            }
            target.x += step;
        }
        require(rejectedFirst,
                "first distant observation waits for confirmation");
        if (!recovered) std::cerr << "distant recovery step=" << step << '\n';
        require(recovered,
                "distant candidate with sustained identity is reacquired");
    }
    }
}

void testDistantRecoveryDoesNotAcceptIsolatedOrDifferentTarget()
{
    for (bool differentTarget : {false, true}) {
        TargetTracker tracker;
        TrackConfig config;
        config.enableMotionGate = false;
        config.enableKcf = false;
        config.maxCoastFrames = 20;
        tracker.setConfig(config);
        const cv::Mat background = texturedScene(320, 240, 0x2867);
        const cv::Rect initial(65, 95, 24, 24);
        const cv::Rect distant(125, 95, 24, 24);
        cv::Mat first = background.clone();
        drawSyntheticTarget(first, initial);
        require(tracker.initialize(first, cv::Rect2f(initial), 1),
                "distant false candidate initialization");
        qint64 timestamp = 1;
        for (int i = 0; i < 3; ++i) {
            timestamp += 33333333;
            require(tracker.process(background, timestamp).status == TrackStatus::Coasting,
                    "distant false candidate starts after loss");
        }
        for (int i = 0; i < 6; ++i) {
            cv::Mat frame = background.clone();
            if (differentTarget) {
                cv::rectangle(frame, distant, cv::Scalar(15), cv::FILLED);
            } else if (i == 0) {
                drawSyntheticTarget(frame, distant);
            }
            timestamp += 33333333;
            const TrackResult result = tracker.process(frame, timestamp);
            require(result.status != TrackStatus::Tracking
                    || centerError(result, distant) > 8.0f,
                    "isolated or different distant candidate is not acquired");
        }
    }
}

void testTrackingBoxDisplayFilter()
{
    TrackingBoxDisplayFilter filter;
    TrackResult display;
    qint64 timestamp = 0;
    auto feed = [&](TrackResult source) {
        source.frameTimestampNs = timestamp;
        timestamp += 33333333;
        require(filter.update(source, &display), "valid frame has a display box");
        return source;
    };
    auto restart = [&]() {
        filter.reset();
        timestamp = 0;
        feed(trackedBox(100.0f, 100.0f));
    };
    auto at = [&](float x, float y) {
        return cv::norm(display.center - cv::Point2f(x, y)) < 1.0e-4f;
    };

    restart();
    feed(trackedBox(103.0f, 104.0f));
    require(at(103.0f, 104.0f), "small motion is not delayed");
    feed(trackedBox(115.0f, 104.0f));
    require(at(109.0f, 104.0f), "normal motion still has a six-pixel step limit");

    restart();
    const TrackResult diagonal = trackedBox(112.0f, 116.0f);
    feed(diagonal);
    require(at(103.6f, 104.8f), "limit applies to 2D distance, not each axis");
    require(diagonal.center == cv::Point2f(112.0f, 116.0f),
            "display filtering does not change the raw control position");

    restart();
    feed(trackedBox(160.0f, 100.0f));
    require(at(100.0f, 100.0f), "first unexpected sixty-pixel jump is held");
    feed(trackedBox(160.0f, 100.0f));
    require(at(100.0f, 100.0f), "two frames are not sufficient to confirm a jump");
    feed(trackedBox(160.0f, 100.0f));
    require(at(106.0f, 100.0f), "third stable frame confirms but cannot snap");
    for (int step = 2; step <= 10; ++step) {
        const cv::Point2f previous = display.center;
        feed(trackedBox(160.0f, 100.0f));
        require(cv::norm(display.center - previous) <= 6.0001f,
                "confirmed jump never bypasses the step limit");
        require(at(100.0f + 6.0f * step, 100.0f),
                "confirmed position is approached without re-entering confirmation");
    }

    restart();
    feed(trackedBox(160.0f, 100.0f));
    feed(trackedBox(102.0f, 100.0f));
    require(at(102.0f, 100.0f), "one-frame outlier does not displace the box");

    restart();
    TrackResult low = trackedBox(160.0f, 100.0f);
    low.confidence = 0.64f;
    for (int frame = 0; frame < 20; ++frame)
        feed(low);
    require(at(100.0f, 100.0f), "no timeout accepts a low-confidence jump");
    TrackResult good = low;
    good.confidence = 0.65f;
    feed(good);
    feed(low);
    feed(good);
    feed(good);
    require(at(100.0f, 100.0f), "low confidence interrupts consecutive confirmation");
    feed(good);
    require(at(106.0f, 100.0f), "confidence threshold is inclusive");

    restart();
    for (float x : {160.0f, 180.0f, 150.0f})
        feed(trackedBox(x, 100.0f));
    require(at(100.0f, 100.0f), "inconsistent candidate direction restarts confirmation");
    feed(trackedBox(151.0f, 100.0f));
    require(at(100.0f, 100.0f), "restarted candidate still needs three frames");
    feed(trackedBox(153.0f, 100.0f));
    require(at(106.0f, 100.0f), "positions within five pixels confirm a stationary jump");

    restart();
    for (int frame = 1; frame <= 3; ++frame) {
        TrackResult rapid = trackedBox(100.0f + 60.0f * frame, 100.0f);
        rapid.velocity = cv::Point2f(1800.0f, 0.0f);
        feed(rapid);
        require(at(frame < 3 ? 100.0f : 106.0f, 100.0f),
                "candidate velocity cannot prematurely validate its own jump");
    }

    filter.reset();
    timestamp = 0;
    TrackResult rapid = trackedBox(100.0f, 100.0f);
    rapid.velocity = cv::Point2f(900.0f, 0.0f);
    feed(rapid);
    float totalMovement = 0.0f;
    for (int frame = 1; frame <= 10; ++frame) {
        const cv::Point2f previous = display.center;
        rapid = trackedBox(100.0f + 30.0f * frame, 100.0f);
        rapid.velocity = cv::Point2f(900.0f, 0.0f);
        feed(rapid);
        totalMovement += cv::norm(display.center - previous);
        require(at(100.0f + 6.0f * frame, 100.0f),
                "prediction uses unsmoothed motion and fast motion is always limited");
        if (frame % 5 == 0) {
            require(totalMovement <= 30.0001f, "five updates travel at most thirty pixels");
            totalMovement = 0.0f;
        }
    }
    // Two nominal frame intervals elapsed: prediction uses time, display earns one step.
    timestamp += 33333333;
    rapid = trackedBox(460.0f, 100.0f);
    rapid.velocity = cv::Point2f(900.0f, 0.0f);
    feed(rapid);
    require(at(166.0f, 100.0f), "dropped frames do not accumulate display movement");

    restart();
    TrackResult repeated = feed(trackedBox(160.0f, 100.0f));
    for (int retry = 0; retry < 20; ++retry)
        require(filter.update(repeated, &display), "duplicate frame keeps the previous box");
    require(at(100.0f, 100.0f), "duplicates do not count as confirmation frames");
    feed(trackedBox(160.0f, 100.0f));
    require(at(100.0f, 100.0f), "second distinct frame still waits");
    repeated = feed(trackedBox(160.0f, 100.0f));
    require(at(106.0f, 100.0f), "third distinct frame confirms");
    filter.update(repeated, &display);
    repeated.frameTimestampNs -= 33333333;
    filter.update(repeated, &display);
    require(at(106.0f, 100.0f), "duplicate and older frames cannot move the display");

    restart();
    feed(trackedBox(160.0f, 100.0f));
    timestamp += 500000000;
    feed(trackedBox(160.0f, 100.0f));
    feed(trackedBox(160.0f, 100.0f));
    require(at(100.0f, 100.0f), "long frame gap breaks consecutive confirmation");
    feed(trackedBox(160.0f, 100.0f));
    require(at(106.0f, 100.0f), "confirmation restarts after the gap");

    restart();
    TrackResult coasting = trackedBox(160.0f, 100.0f);
    coasting.status = TrackStatus::Coasting;
    for (int frame = 0; frame < 5; ++frame)
        feed(coasting);
    require(at(100.0f, 100.0f), "coasting predictions cannot confirm an abnormal observation");
    coasting = trackedBox(112.0f, 100.0f);
    coasting.status = TrackStatus::Coasting;
    feed(coasting);
    require(at(106.0f, 100.0f), "normal coasting is also step limited");

    restart();
    for (int frame = 0; frame < 20; ++frame) {
        const cv::Size2f previous = display.box.size();
        feed(trackedBox(100.0f, 100.0f, 50.0f, 10.0f));
        require(std::fabs(display.box.width - previous.width) <= 2.0001f
                && std::fabs(display.box.height - previous.height) <= 2.0001f,
                "width and height each change by at most two pixels");
        require(at(100.0f, 100.0f)
                && std::fabs(display.box.x + display.box.width * 0.5f - 100.0f) < 1.0e-4f
                && std::fabs(display.box.y + display.box.height * 0.5f - 100.0f) < 1.0e-4f,
                "size smoothing keeps the rectangle and crosshair centered together");
    }
    require(display.box.width == 50.0f && display.box.height == 10.0f,
            "size smoothing eventually reaches the requested size");

    TrackResult lost;
    lost.status = TrackStatus::Lost;
    require(!filter.update(lost, &display), "lost target clears the display filter");
    timestamp = 0;
    feed(trackedBox(400.0f, 200.0f));
    require(at(400.0f, 200.0f), "new target is initialized immediately after loss");
    filter.reset();
    feed(trackedBox(20.0f, 20.0f));
    require(at(20.0f, 20.0f), "manual reselection clears old positions and limits");
}

void testAmbiguousPeakRejected()
{
    TargetTracker tracker;
    TrackConfig config;
    config.enableMotionGate = false;
    config.motionAssistIntervalFrames = 0;
    config.maxCoastFrames = 3;
    tracker.setConfig(config);

    cv::Mat uniform(180, 260, CV_8UC1, cv::Scalar(90));
    const cv::Rect target(90, 70, 24, 24);
    require(tracker.initialize(uniform, cv::Rect2f(target), 0),
            "ambiguous-peak initialization");

    const TrackResult result = tracker.process(uniform, 33333333);
    require(result.status == TrackStatus::Coasting,
            "uniform template with tied peaks is not accepted");
    require(result.peakUniqueness < 0.15f,
            "tied template peaks report low uniqueness");
}

void testNormalMatchAbsoluteDisplacementGate()
{
    TargetTracker tracker;
    TrackConfig config;
    config.enableMotionGate = false;
    config.motionAssistIntervalFrames = 0;
    config.minSearchMarginPx = 20;
    config.maxSearchMarginPx = 30;
    config.recoverySearchMarginPx = 96;
    config.recoveryLargeJumpPx = 12.0;
    config.maxPeakToSecondPeakRatio = 1.0;
    config.acceptConfidence = 0.50;
    config.maxCoastFrames = 3;
    tracker.setConfig(config);

    const cv::Rect initialTarget(80, 100, 24, 24);
    const cv::Mat background = syntheticFrame(initialTarget, 900, false);
    cv::Mat first = background.clone();
    drawSyntheticTarget(first, initialTarget);
    require(tracker.initialize(first, cv::Rect2f(initialTarget), 0),
            "normal displacement gate initialization");

    const cv::Rect jumpedTarget(initialTarget.x + 20,
                                initialTarget.y,
                                initialTarget.width,
                                initialTarget.height);
    cv::Mat jumped = background.clone();
    drawSyntheticTarget(jumped, jumpedTarget);
    const TrackResult result = tracker.process(jumped, 33333333);

    if (!result.normalMatchJumpRejected) {
        std::cerr << "normal gate status="
                  << TargetTracker::statusName(result.status)
                  << " confidence=" << result.confidence
                  << " appearance=" << result.appearance
                  << " anchor=" << result.anchorScore
                  << " peakUniqueness=" << result.peakUniqueness
                  << " recoveryJumpReject="
                  << result.recoveryJumpRejected << '\n';
    }
    require(result.normalMatchJumpRejected,
            "normal match exceeding the absolute step is rejected");
    require(result.status == TrackStatus::Coasting,
            "normal large jump falls back to recovery safety policy");
    require(!result.recoveryStepLimited,
            "unconfirmed normal large jump is not applied");
    require(result.center.x < jumpedTarget.x,
            "normal large jump does not move directly to the candidate");
}

#if 0 // 冻结帧重定位停用时不执行此测试
void testSelectionReacquisition()
{
    const cv::Rect selected(80, 80, 24, 20);
    cv::Mat frozen(200, 260, CV_8UC1, cv::Scalar(70));
    cv::Mat patch(selected.size(), CV_8UC1);
    cv::RNG rng(0x6217);
    rng.fill(patch, cv::RNG::UNIFORM, 20, 235);
    patch.copyTo(frozen(selected));

    auto currentFrame = [&](const cv::Rect &location, bool present) {
        cv::Mat frame(frozen.size(), frozen.type(), cv::Scalar(70));
        if (present)
            patch.copyTo(frame(location));
        return frame;
    };

    const cv::Rect moved(120, 108, selected.width, selected.height);
    TargetTracker found;
    const cv::Mat movedFrame = currentFrame(moved, true);
    require(found.initializeFromSelection(frozen, movedFrame, selected, 0),
            "selection reacquires target moved within five-box search region");
    const TrackResult result = found.process(movedFrame, 33333333);
    require(result.status == TrackStatus::Tracking && centerError(result, moved) <= 3.0f,
            "tracker starts at the reacquired position on the current frame");

    TargetTracker outside;
    const cv::Rect far(150, 80, selected.width, selected.height);
    require(!outside.initializeFromSelection(frozen, currentFrame(far, true), selected, 0),
            "selection cannot acquire target outside the five-box search region");

    TargetTracker missing;
    require(!missing.initializeFromSelection(frozen, currentFrame(selected, false), selected, 0),
            "selection reports failure when target is absent");

    cv::Mat ambiguous = currentFrame(moved, true);
    const cv::Rect duplicate(60, 50, selected.width, selected.height);
    patch.copyTo(ambiguous(duplicate));
    TargetTracker ambiguousTracker;
    require(!ambiguousTracker.initializeFromSelection(frozen, ambiguous, selected, 0),
            "selection rejects two equally plausible targets");

    const cv::Rect edgeSelection(2, 3, selected.width, selected.height);
    cv::Mat edgeFrozen(frozen.size(), frozen.type(), cv::Scalar(70));
    patch.copyTo(edgeFrozen(edgeSelection));
    const cv::Rect edgeMoved(28, 22, selected.width, selected.height);
    TargetTracker edge;
    require(edge.initializeFromSelection(edgeFrozen, currentFrame(edgeMoved, true), edgeSelection, 0),
            "selection reacquires near image edge with clipped search region");
}

#endif

void testOptionalColorFrame()
{
    const cv::Rect target(90, 80, 24, 20);
    const cv::Mat gray = syntheticFrame(target, 0, true);
    cv::Mat color;
    cv::cvtColor(gray, color, cv::COLOR_GRAY2BGR);
    TargetTracker baseline, colored, invalid;
    require(baseline.initialize(gray, target, 0), "gray initialization succeeds");
    require(colored.initialize(gray, target, 0, color), "color initialization succeeds");
    require(colored.hasColorAnchor(), "valid color frame creates an anchor");
    const cv::Mat wrongSize(20, 20, CV_8UC3, cv::Scalar());
    require(invalid.initialize(gray, target, 0, wrongSize), "invalid color falls back to gray");
    require(!invalid.hasColorAnchor(), "invalid color creates no anchor");
    const TrackResult a = baseline.process(gray, 33333333);
    const TrackResult b = colored.process(gray, 33333333, color);
    const TrackResult c = invalid.process(gray, 33333333, wrongSize);
    require(!a.colorFrameAvailable && b.colorFrameAvailable && !c.colorFrameAvailable,
            "color availability reflects each frame");
    require(a.status == b.status && a.status == c.status
            && cv::norm(a.center - b.center) < 1e-4
            && cv::norm(a.center - c.center) < 1e-4
            && std::fabs(a.confidence - b.confidence) < 1e-5
            && std::fabs(a.confidence - c.confidence) < 1e-5,
            "optional color does not change gray tracking");
    require(!colored.process(gray, 66666666, gray).colorFrameAvailable,
            "wrong color type falls back on the next frame");
    require(!colored.process(gray, 99999999).colorFrameAvailable,
            "gray-only call does not reuse previous color availability");
    colored.reset();
    require(!colored.hasColorAnchor(), "reset clears color anchor");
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
    testLongOcclusionRecovery();
    testSlowAndStationaryDistantRecovery();
    testDistantRecoveryDoesNotAcceptIsolatedOrDifferentTarget();
    testCoastingRecoveryVelocityInterval();
    testMovingTarget();
    testFastTargetStartupRecovery();
    testStationaryTarget();
    testFastCameraJumpRecovery();
    testRecoveryRejectsWeakReverseCandidate();
    testRecoveryRejectsUnsupportedLargeJump();
    testMotionAssistParametersAndRecentering();
    testNearStationaryProbeReacquiresAndRecenters();
    testNearStationaryLargeJumpWaitsForConfirmation();
    testNearStationarySustainedMotionResumesTracking();
    testTrackingBoxDisplayFilter();
    testAmbiguousPeakRejected();
    testNormalMatchAbsoluteDisplacementGate();
    testKcfTranslationEstimate();
    testKcfMaintainsTrackingThroughBackgroundPanAndGain();
    testBackgroundCompensationWithIndependentTargetMotion();
    testUnreliableBackgroundMotionFallsBackSafely();
    testKcfPredictionPriorSuppressesBackgroundDistractor();
    testCoastingSearchScalesWithSelectionBox();
    // testSelectionReacquisition(); // 冻结帧重定位暂时停用
    testOptionalColorFrame();
    testInvalidInitialization();
    std::cout << "template_tracker_selftest: PASS\n";
    return 0;
}
