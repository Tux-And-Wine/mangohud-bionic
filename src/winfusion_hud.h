#pragma once

/*
 * 安卓侧 HUD 的数据出口 —— WinFusion 专有，与 MangoHud 自身的开关无关。
 *
 * 定位：本节点只是「借用 MangoHud 已经在算的东西」，把 fps 与图形 API 送进一块
 * 共享文件映射，交给容器外的安卓 App 去画。它不参与 MangoHud 的绘制、不读
 * MANGOHUD、不看 no_display、不碰黑名单 —— 那些都是 MangoHud 自己的事。
 *
 * 通道：独立的 hud.shm（与 winfusionhelper.exe 的 helper.shm 无关）。安卓侧宿主
 * 建文件、这里只打开，路径由 WINFUSION_HUD_SHM 环境变量给出（与 WINFUSION_NET_SHM
 * 同一做法：容器里的 unix 侧没有 C: 盘符映射，只能拿宿主绝对路径）。文件头的
 * MAGIC/VERSION/SIZE 校验不过就不写；布局以 src/winfusion_hud.c 为准。
 *
 * 开关：WINFUSION_HUD=1。按值判断，空串或 0 视为关（与 MANGOHUD=0 的语义
 * 对齐）；关着时节点连文件都不打开。
 *
 * 层的加载不由本节点控制：rootfs 里的标准 Vulkan loader 按
 * usr/share/vulkan/implicit_layer.d 下的清单处理。宿主不再下发
 * VK_INSTANCE_LAYERS / VK_LAYER_PATH，避免把整条层链写死成 MangoHud、
 * 挤掉其他 layer 插件；MangoHud 自己的 HUD 仍走它的 MANGOHUD=1。
 *
 * 本节点只认 WINFUSION_HUD —— 用户只想开安卓 HUD 时，层进来只干采集的活（绘制被
 * overlay_params.cpp 强制 no_display 关掉）；只想开 MangoHud 时，节点什么都不做。
 * 两个 HUD 完全独立。
 *
 * 帧时间由本节点自己算，不复用 MangoHud 的 sw_stats.last_present_time：那个字段
 * 只在 update_hud_info() 里更新，而 update_hud_info() 被 no_display 挡着 ——
 * 用户关掉 MangoHud 自己的 HUD 时它就停了。本节点要独立于那个开关。
 */

#ifdef __cplusplus
extern "C" {
#endif

/* 一帧的信息。由调用方从 MangoHud 那边读出来传进来（只读，不回调改它）。 */
struct winfusion_hud_frame_info
{
    unsigned int engine;        /* MangoHud 的 EngineTypes 枚举值 */
    unsigned int engine_ver;    /* 打包成 major<<16 | minor<<8 | patch，0 表示没有 */
    unsigned int application_version;
    const char *gpu_name;       /* GPU 型号（sw_stats.gpuName），可为 NULL（不写） */
};

/*
 * 初始化节点。
 *
 * 在 MangoHud 初始化路径里调一次即可；没设 WINFUSION_HUD 时它什么都不做。
 * 重复调用是安全的（内部只初始化一次）。
 *
 * 失败只记日志、不抛：安卓 HUD 连不上不该影响游戏本身。
 */
void winfusion_hud_init( void );

/*
 * 上报一帧。
 *
 * 由 present 拦截点每帧调一次（Vulkan 的 before_present / OpenGL 的 swap 拦截）。
 * 挂在这里而不是挂在 update_hud_info() 里，是因为后者被 no_display 挡着。
 *
 * 帧时间由本函数自己按调用间隔算；第一次调用只记时刻、不上报。
 *
 * @param info 当前帧的引擎信息；可为 NULL（此时只上报 fps，引擎字段清零）
 */
void winfusion_hud_frame( const struct winfusion_hud_frame_info *info );

/* 节点是否已成功接上映射。供调试用。 */
int winfusion_hud_active( void );

#ifdef __cplusplus
}
#endif
