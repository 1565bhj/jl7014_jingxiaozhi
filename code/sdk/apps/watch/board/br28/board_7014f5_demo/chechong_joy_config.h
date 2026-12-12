#ifndef CHECHONG_JOY_CONFIG_H
#define CHECHONG_JOY_CONFIG_H

/* 4G 模组与 JoyInside 平台对接总开关（改这一个宏即可）。
 *   1 = 默认。上电后给 4G 模组上电（PC1）、初始化 UART1（PB4/PB5），
 *       跑 SIM/注册/PDP/DNS/TLS/WebSocket 状态机，与平台对话。
 *   0 = 完全不碰 4G 模组：不拉 VBAT_LTE、不开 UART1、不建 WS 连接，
 *       同时把设备鉴权 / 实时麦克风 / 双工对话一起归零（它们都依赖平台链路）。
 *       此时 LCD、按键、GPS(UART2/PG3)、提示音、喇叭播放等本地功能不受影响；
 *       唤醒词命中会退回到本地麦克风采集测试（CC_JOY_LIVE_MIC=0 时的原有分支）。
 * 注意：关掉后 PC1 不再被驱动，VBAT_LTE 由板上的下拉保持关闭。
 */
#ifndef CC_JOY_MODEM_ENABLE
#define CC_JOY_MODEM_ENABLE 1
#endif

/* Copy chechong_joy_credentials.example.h to chechong_joy_credentials.local.h
 * to enable device-side getToken in both Make and Code::Blocks builds. */
#ifdef __has_include
#if __has_include("chechong_joy_credentials.local.h")
#include "chechong_joy_credentials.local.h"
#define CC_JOY_DEVICE_AUTH 1
#endif
#endif

#ifndef CC_JOY_DEVICE_AUTH
#define CC_JOY_DEVICE_AUTH 0
#elif !defined(CC_JOY_ACCESS_KEY_ID) || !defined(CC_JOY_ACCESS_KEY_SECRET) || !defined(CC_JOY_BOT_ID)
#error "Local JoyInside header must define the access key ID, secret and bot ID"
#else
typedef char cc_joy_require_credentials[
    sizeof("" CC_JOY_ACCESS_KEY_ID) > 1 && sizeof("" CC_JOY_ACCESS_KEY_SECRET) > 1 &&
    sizeof("" CC_JOY_BOT_ID) > 1 ? 1 : -1];
#endif

/* 4G/平台总开关关闭时，把依赖平台链路的三个开关一并归零，
 * 这样就不会再去启动 WS、麦克风上行和双工对话。 */
#if !CC_JOY_MODEM_ENABLE
#undef CC_JOY_DEVICE_AUTH
#define CC_JOY_DEVICE_AUTH 0
#undef CC_JOY_LIVE_MIC
#define CC_JOY_LIVE_MIC 0
#undef CC_JOY_DUPLEX
#define CC_JOY_DUPLEX 0
#endif

/* The HTTPS-only probe shares UART1 bootstrap but must not start the cloud
 * voice session. It is opt-in and never turns the board's modem switch on. */
#if defined(CC_HTTPS_TEST_ENABLE) && CC_HTTPS_TEST_ENABLE
#undef CC_JOY_DEVICE_AUTH
#define CC_JOY_DEVICE_AUTH 0
#undef CC_JOY_LIVE_MIC
#define CC_JOY_LIVE_MIC 0
#undef CC_JOY_DUPLEX
#define CC_JOY_DUPLEX 0
#endif

/* Isolated test modes keep voice off; normal scenic mode uses its owner. */
#if defined(CC_SCENIC_DIALOG_ENABLE) && CC_SCENIC_DIALOG_ENABLE && !CC_HTTPS_TEST_ENABLE && CC_JOY_MODEM_ENABLE
#define CC_SCENIC_DIALOG_ACTIVE 1
#else
#define CC_SCENIC_DIALOG_ACTIVE 0
#endif

/* Set to 0 to replay the fixed-question integration test on a configured board. */
#ifndef CC_JOY_LIVE_MIC
#define CC_JOY_LIVE_MIC CC_JOY_DEVICE_AUTH
#endif
#if CC_JOY_LIVE_MIC && !CC_JOY_DEVICE_AUTH
#error "Live microphone dialogue requires JoyInside device credentials"
#endif

/* Set to 0 to keep the six-second, manually ended microphone test. */
#ifndef CC_JOY_DUPLEX
#define CC_JOY_DUPLEX CC_JOY_LIVE_MIC
#endif
#if CC_JOY_DUPLEX && !CC_JOY_LIVE_MIC
#error "Duplex dialogue requires a live microphone"
#endif

#if CC_SCENIC_DIALOG_ACTIVE && (!CC_JOY_DEVICE_AUTH || !CC_JOY_LIVE_MIC || !CC_JOY_DUPLEX)
#error "Scenic dialogue mode requires configured credentials and duplex voice"
#endif

#endif
