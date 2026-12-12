#ifndef CHECHONG_SCENIC_H
#define CHECHONG_SCENIC_H
#include "chechong_https.h"
#include "chechong_joy_config.h"

#define CC_SCENIC_BUSINESS_ACTIVE ((CC_SCENIC_TEST_ENABLE && CC_HTTPS_TEST_ENABLE == 4) || CC_SCENIC_DIALOG_ACTIVE)

/* Fresh real GPS and BLE: single-shot in isolated tests, periodic in standby.
 * Explicit sample test ID, never derived from cloud credentials or real GPS. */
#ifndef CC_SCENIC_TEST_DEVICE_ID
#define CC_SCENIC_TEST_DEVICE_ID "JXZ-TERM-0001"
#endif
/* 0 queued; 1 waiting for fresh real GPS/complete BLE names; negative means
 * queue failure. Caller controls scheduling; no automatic HTTP POST retry.
 * Unknown metre accuracy is omitted, never copied from HDOP. */
int cc_scenic_test_queue(unsigned now);
/* Parse/log while result.body is still owned; no pointers survive release.
 * 1 valid successful schema (possibly empty), 0 business non-success,
 * -1 transport/HTTP/JSON/schema error. Does not download or play audio. */
int cc_scenic_parse_result(const struct cc_https_result *result);
#endif
