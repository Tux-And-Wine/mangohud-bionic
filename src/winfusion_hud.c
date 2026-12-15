/*
 * 安卓侧 HUD 的数据出口 —— 见 winfusion_hud.h 里的定位说明。
 *
 * 这个文件不属于 MangoHud 的任何既有子系统：它不读 MangoHud 的配置、不改它的
 * 绘制路径、不参与它的黑名单。它只做三件事：
 *   ① 打开宿主给的 hud.shm 并 mmap；
 *   ② 自己按 present 间隔算帧时间；
 *   ③ 把 fps / 引擎 / 引擎版本「先清 VALID、写完置 VALID」地写进去。
 *
 * 布局以此为准，安卓侧 app/src/main/java/com/winfusion/feature/hud/shm/
 * WfHudShm.java 是它的 Java 版本，任何改动必须两边一起改。
 */

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "mesa/util/os_time.h"

#include "winfusion_hud.h"

/* ---- 与 WfHudShm.java 一致 ---- */
#define WF_HUD_MAGIC        0x32484657u  /* 'W''F''H''2' */
#define WF_HUD_VERSION      1u
#define WF_HUD_SIZE         4096u

#define WF_OFF_MAGIC        0x00
#define WF_OFF_VERSION      0x04
#define WF_OFF_SIZE         0x08
#define WF_OFF_HUD          0x40

/* 以下偏移相对 HUD 块基址（文件基址 + WF_OFF_HUD） */
#define WF_HUD_TICK         0x00    /* u32 自增计数：宿主据它判断"还在写" */
#define WF_HUD_FPS          0x04    /* f32 */
#define WF_HUD_FRAMETIME    0x08    /* f32，毫秒 */
#define WF_HUD_ENGINE       0x0C    /* u32，MangoHud EngineTypes */
#define WF_HUD_ENGINE_VER   0x10    /* u32，major<<16|minor<<8|patch */
#define WF_HUD_APP_VERSION  0x14    /* u32 */
#define WF_HUD_PID          0x18    /* u32 */
#define WF_HUD_FLAGS        0x1C    /* u32 */
#define WF_HUD_GPU_NAME     0x20    /* 定长 48 字节，GPU 型号，0 结尾 */
#define WF_HUD_GPU_NAME_SIZE 48

#define WF_HUD_FLAG_VALID   0x00000001u

static unsigned char *hud_view;         /* NULL = 没接上 */
static uint32_t       hud_tick;
static uint64_t       hud_last_ns;      /* 采样窗口的起点；0 = 还没采过 */
static uint32_t       hud_frame_count;  /* 窗口内的帧数 */
static int            hud_inited;

static inline uint32_t *u32_at( unsigned int off ) { return (uint32_t *)(hud_view + off); }
static inline float    *f32_at( unsigned int off ) { return (float *)(hud_view + off); }

/* 环境变量按值判断：空串和 "0" 都算关。宿主固定下发 "1"，这里只是让手工
 * 调成 WINFUSION_HUD=0 时能和 MANGOHUD=0 保持同一种语义。 */
static int env_enabled( const char *name )
{
    const char *value = getenv( name );
    return value && value[0] && strcmp( value, "0" ) != 0;
}


void winfusion_hud_init( void )
{
    const char *path;
    int fd;

    if (hud_inited) return;
    hud_inited = 1;

    /* 开关与 MangoHud 自己的 HUD 无关：层是否加载由 rootfs 的 Vulkan loader 与层
     * 清单决定，节点只认 WINFUSION_HUD。这个开关只决定「安卓 HUD 要不要工作」，
     * 永远不把 MANGOHUD 拉进来 —— 用户只想开安卓 HUD 时，游戏窗口里不会因此
     * 出现 MangoHud 自己的 HUD；反之亦然。 */
    if (!env_enabled( "WINFUSION_HUD" ))
        return;

    path = getenv( "WINFUSION_HUD_SHM" );
    if (!path || !path[0])
    {
        fprintf( stderr, "[wf-hud] WINFUSION_HUD=1 but no WINFUSION_HUD_SHM, node disabled\n" );
        return;
    }
    fprintf( stderr, "[wf-hud] shm path: %s\n", path );

    /* 宿主建文件、这里只打开；宿主可能还没建好，那就等下一次进程启动再来，
     * 不做重试 —— 每次启动游戏都会重新走一遍 init。 */
    fd = open( path, O_RDWR );
    if (fd < 0)
    {
        fprintf( stderr, "[wf-hud] open failed: %s\n", strerror( errno ));
        return;
    }

    /* 文件长度不对就不要碰：布局对不上时写进去只会让宿主读到垃圾。 */
    {
        off_t size = lseek( fd, 0, SEEK_END );
        if (size != WF_HUD_SIZE)
        {
            fprintf( stderr, "[wf-hud] bad shm size: %ld (want %u)\n",
                     (long)size, WF_HUD_SIZE );
            close( fd );
            return;
        }
    }

    hud_view = mmap( NULL, WF_HUD_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0 );
    close( fd );

    if (hud_view == MAP_FAILED)
    {
        fprintf( stderr, "[wf-hud] mmap failed: %s\n", strerror( errno ));
        hud_view = NULL;
        return;
    }

    /* 头部由宿主写，布局或版本对不上就整块不碰，免得写进别的协议里。 */
    if (*u32_at( WF_OFF_MAGIC ) != WF_HUD_MAGIC ||
        *u32_at( WF_OFF_VERSION ) != WF_HUD_VERSION ||
        *u32_at( WF_OFF_SIZE ) != WF_HUD_SIZE)
    {
        fprintf( stderr, "[wf-hud] bad shm header, node disabled\n" );
        munmap( hud_view, WF_HUD_SIZE );
        hud_view = NULL;
        return;
    }

    /* 关键：u32_at()/f32_at() 用的是 HUD 块内偏移，所以指针必须指向 HUD 块基址
     * （文件基址 + WF_OFF_HUD），而不是文件开头。不加上这个偏移，节点会把 fps 等
     * 数据写进文件头，正好盖掉宿主的 MAGIC/VERSION/SIZE。 */
    hud_view += WF_OFF_HUD;

    /* 不清零这一块。
     *
     * 容器里每个图形进程都会走到这里（explorer / helper / 游戏各一份），清零会把
     * 别的进程正在写的那一帧打断 —— 三个进程轮流清，宿主就永远等不到完整的 VALID。
     * 块里的内容由写方用「先清 VALID、写完再置 VALID」的次序保证一致性，初始化时不必动。 */

    fprintf( stderr, "[wf-hud] node attached, offset=0x%x\n", WF_OFF_HUD );
}

int winfusion_hud_active( void )
{
    return hud_view != NULL;
}

void winfusion_hud_frame( const struct winfusion_hud_frame_info *info )
{
    uint64_t now;

    if (!hud_view)
        return;

    now = os_time_get_nano();

    /* 采样窗口：窗口内只数帧，满 1 秒才发布一次平均值。
     *
     * 不能每帧都发布瞬时 fps（1000 / 帧间隔）：那样数字一帧一跳，几十 fps 时宿主
     * 上的数字每帧都在变，快到根本看不清。MangoHud 自己的 HUD 也是按采样周期
     * （fps_sampling_period）聚合的，这里对齐它的观感：1 秒一个数。 */
    if (!hud_last_ns)
    {
        hud_last_ns = now;
        hud_frame_count = 0;
        return;
    }

    hud_frame_count++;

    {
        uint64_t delta_ns = now - hud_last_ns;
        float frametime_ms, fps;

        /* 窗口没满 1 秒：这一帧只计数，不发布 —— 首份数据除外。
         *
         * 首份数据不等满窗：第二帧一到就发布（hud_tick == 0 表示本进程还没发布过）。
         * 这样宿主不用干等整整 1 秒才见到 HUD —— 刚启动程序时帧率不稳定、首份数字
         * 抖动大，这是正常现象，后面每份都是完整 1 秒窗口的平均值。 */
        if (delta_ns < 1000000000ull && hud_tick != 0)
            return;

        /* 窗口被拉得极长（游戏暂停 / 切走再切回）：不算数，直接重置窗口。
         * 否则会发布一次「2 秒 1 帧 = 0.5 fps」的怪值，宿主上闪一下假帧率。 */
        if (delta_ns > 2000000000ull)
        {
            hud_last_ns = now;
            hud_frame_count = 0;
            return;
        }

        /* 窗口已满（1~2 秒之间）：发布窗口平均值。
         * 用帧数 / 窗口时长算 fps，抹平单帧抖动。 */
        frametime_ms = (float)delta_ns / 1000000.0f / (float)hud_frame_count;
        fps = frametime_ms > 0.0f ? 1000.0f / frametime_ms : 0.0f;

        /* 不用 seqlock。
         *
         * 容器里可能有多个进程同时在写这一块（explorer、helper、游戏进程各一份
         * MangoHud），而 seqlock 要求「写方独占序号」—— 多个写方各写各的 seq 会互相
         * 覆盖，某个进程停在奇数上之后，宿主就永远读不到有效数据。
         *
         * 这里改成「先清 VALID，写完数据再置 VALID」：宿主看到 VALID 就是完整的一帧，
         * 看到没有就跳过。fps / engine 都是单个 32 位值，写本身是原子的；即使两个进程
         * 交错，读到的也只是「某个进程的某一帧」，不会撕裂成半新半旧。
         *
         * 代价：极端情况下宿主可能读到「它自己刚置 VALID 但 pid 已换成别的进程」的
         * 组合。对 FPS 显示来说这无所谓 —— 谁在画都在画，帧率都是这个容器里的。 */
        *u32_at( WF_HUD_FLAGS ) = 0;
        __sync_synchronize();

        *f32_at( WF_HUD_FPS )        = fps;
        *f32_at( WF_HUD_FRAMETIME )  = frametime_ms;
        *u32_at( WF_HUD_ENGINE )     = info ? info->engine : 0u;
        *u32_at( WF_HUD_ENGINE_VER ) = info ? info->engine_ver : 0u;
        *u32_at( WF_HUD_APP_VERSION )= info ? info->application_version : 0u;
        *u32_at( WF_HUD_PID )        = (uint32_t)getpid();

        /* GPU 型号：48 字节定长字符串，0 结尾。每帧跟着标量一起写（先清 VALID、
         * 写完置 VALID 的次序保证宿主读到的是一整帧）。没拿到就写空串。 */
        if (info && info->gpu_name && info->gpu_name[0])
        {
            strncpy( (char *)(hud_view + WF_HUD_GPU_NAME), info->gpu_name,
                     WF_HUD_GPU_NAME_SIZE - 1 );
            hud_view[ WF_HUD_GPU_NAME + WF_HUD_GPU_NAME_SIZE - 1 ] = '\0';
        }
        else
        {
            hud_view[ WF_HUD_GPU_NAME ] = '\0';
        }

        __sync_synchronize();

        *u32_at( WF_HUD_TICK )       = ++hud_tick;
        *u32_at( WF_HUD_FLAGS )      = WF_HUD_FLAG_VALID;

        /* 这个窗口结束，开下一个：起点和计数都重置。 */
        hud_last_ns = now;
        hud_frame_count = 0;
    }
}
