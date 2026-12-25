// Trend of each reading over the last half hour, for the small arrow on its page: one sample a
// minute in a ring; the arrow shows when the reading moved by more than a set step.
#pragma once

#include <stdbool.h>
#include "levels.h"

#define TREND_SAMPLE_MS 60000
#define TREND_SAMPLES 31  // 30 minutes

// One sample of every reading (ok[m] false: no reading, skipped). Call every TREND_SAMPLE_MS.
void trend_push(const float v[METRIC_COUNT], const bool ok[METRIC_COUNT]);
// +1 rising, -1 falling, 0 steady or not enough samples yet (10 minutes).
int trend_dir(metric_t m);
