// Minimal standalone compatibility header matching Veyra's SceneCadenceAnalyzer::Config.
#pragma once

namespace veyra::core {

class SceneCadenceAnalyzer {
public:
    struct Config {
        double sceneCutHistogramThreshold = 0.5;
        double sceneCutSadThreshold = 0.3;
        double replacementHistogramThreshold = 0.9;
        double replacementSadThreshold = 0.08;
        double flashHistogramThreshold = 0.1;
        double flashSadThreshold = 0.5;
        double duplicateSadThreshold = 0.001;
        double duplicatePtsWindowUs = 1000;
        double cadenceBreakPtsJitterUs = 5000;
    };
};

} // namespace veyra::core
