#ifndef CHECHONG_SCENIC_H
#define CHECHONG_SCENIC_H
#include "chechong_https.h"

/* Stage 4 only: virtual GPS, actual fresh BLE, one request per boot.
 * Explicit sample test ID, never derived from cloud credentials or real GPS. */
#ifndef CC_SCENIC_TEST_DEVICE_ID
#define CC_SCENIC_TEST_DEVICE_ID "JXZ-TERM-0001"
#endif
#define CC_SCENIC_TEST_LON_E7 1192507120
#define CC_SCENIC_TEST_LAT_E7 257143350
#define CC_SCENIC_TEST_ACC_MILLI 8500
/* 0 queued; 1 waiting for complete BLE names; negative ends this boot's test. */
int cc_scenic_test_queue(unsigned now);
/* Parse/log while result.body is still owned; no pointers survive release.
 * 1 valid successful schema (possibly empty), 0 business non-success,
 * -1 transport/HTTP/JSON/schema error. Does not download or play audio. */
int cc_scenic_parse_result(const struct cc_https_result *result);
#endif
