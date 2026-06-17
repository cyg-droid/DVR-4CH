/**
   @file dvr_perf.c
   @brief DVR System with Dynamic Hover Menu & Popup Dialog (Alpha Bit Fixed)
   Copyright Novatek Microelectronics Corp. 2018. All rights reserved.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <pthread.h>
#include <sys/time.h>
#include <sys/mman.h>
#include <asm/ioctl.h>
#include "hdal.h"
#include "vendor_video.h"
#include "hd_debug.h"

// ===== 마우스, 프레임버퍼 관련 헤더 =====
#include <linux/input.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <time.h>

#ifndef FBIO_WAITFORVSYNC
#define FBIO_WAITFORVSYNC _IOW('F', 0x20, __u32)
#endif

#define DVR_PERF_VERSION	"v1.10"

#define CONFIG_ENCODE_H264
#define CONFIG_OSG

#define MAINSTREAM_WIDTH    1920
#define MAINSTREAM_HEIGHT   1080
#define MAINSTREAM_LEN      ((MAINSTREAM_WIDTH * MAINSTREAM_HEIGHT * 3) / 2)

#define SUBSTREAM_WIDTH    	960
#define SUBSTREAM_HEIGHT    480
#define SUBSTREAM_LEN      ((SUBSTREAM_WIDTH * SUBSTREAM_HEIGHT * 3) / 2)
#define MAX_REC_BITSTREAM_NUM  8
#define MAX_PB_BITSTREAM_NUM   8
#define MAX_LV_BITSTREAM_NUM   8
#define ENC_FRAME_RATE         15
#define PB_FRAME_RATE          15

#define INTERVAL_TIME_MS    5000

#ifdef CONFIG_ENCODE_H264
	#define PATTERN_BS_FILE		"1920x1080_ref2.264"
	#define PATTERN_LEN_FILE	"1920x1080_ref2.len"
#else
	#define PATTERN_BS_FILE		"1920x1080_ref1.265"
	#define PATTERN_LEN_FILE	"1920x1080_ref1.len"
#endif

// =========================================================
// [1] 타입 및 구조체 정의
// =========================================================
typedef struct _VIDEO_PLAYBACK {                            
    HD_PATH_ID pb_dec_list[MAX_PB_BITSTREAM_NUM];
	HD_PATH_ID pb_lcd_list[MAX_PB_BITSTREAM_NUM];
	HD_PATH_ID pb_vpe_list[MAX_PB_BITSTREAM_NUM];
	HD_PATH_ID video_out_ctrl;
	HD_VIDEOOUT_SYSCAPS lcd_syscaps;
	pthread_t playback_thread_id;
	int is_playback;
} VIDEO_PLAYBACK;

typedef struct _VIDEO_RECORD {
	HD_PATH_ID rec_cap_list[MAX_REC_BITSTREAM_NUM * 2];	
	HD_PATH_ID rec_enc_list[MAX_REC_BITSTREAM_NUM * 2];	
	HD_VIDEOCAP_SYSCAPS cap_syscaps[MAX_REC_BITSTREAM_NUM];
	pthread_t record_thread_id;
	int is_record;
	int enc_width[MAX_REC_BITSTREAM_NUM * 2];
	int enc_height[MAX_REC_BITSTREAM_NUM * 2];
	HD_PATH_ID rec_stamp_list[MAX_REC_BITSTREAM_NUM * 2];
} VIDEO_RECORD;

typedef struct _VIDEO_LIVEVIEW {
	HD_PATH_ID lv_cap_list[MAX_LV_BITSTREAM_NUM];
	HD_PATH_ID lv_lcd_list[MAX_LV_BITSTREAM_NUM];
	HD_PATH_ID lv_vpe_list[MAX_LV_BITSTREAM_NUM];
	HD_PATH_ID video_out_ctrl;
	HD_VIDEOOUT_SYSCAPS lcd_syscaps;
	HD_VIDEOCAP_SYSCAPS cap_syscaps[MAX_LV_BITSTREAM_NUM];
	UINT32 tmnr_motion_ddr_id;
	UINT32 tmnr_motion_blk_size;
	UINT32 tmnr_motion_count;
	UINT32 tmnr_motion_start;
	int is_liveview;
} VIDEO_LIVEVIEW;

typedef struct {
	CHAR name[40];
	HD_DIM dim;
	HD_COMMON_MEM_VB_BLK blk;
	UINT32 pa;
} STAMP_INFO;

// =========================================================
// [2] 전역 변수 선언
// =========================================================
static UINT dvr_rec_bitstream_num = MAX_REC_BITSTREAM_NUM;
static UINT dvr_lv_bitstream_num = MAX_LV_BITSTREAM_NUM;
static UINT dvr_pb_bitstream_num = MAX_PB_BITSTREAM_NUM;

VIDEO_LIVEVIEW g_lv;
VIDEO_PLAYBACK g_pb;
VIDEO_RECORD g_rec;

int g_lv_tmnr = 1;
int g_focused_ch = -1; 
volatile int g_layout_changed = 0; 

// 마우스, 메뉴, 팝업 관련 상태 변수
int mouse_x = 1920 / 2;
int mouse_y = 1080 / 2;

int menu_visible = 0;
int menu_start_x = 0;
int menu_start_y = 0;
int current_hover_idx = -1; 
#define MENU_W 140
#define MENU_ITEM_H 40

// 팝업 박스 상태 변수
int popup_visible = 0;
int g_last_clicked_menu = -1; 
#define POPUP_W 500
#define POPUP_H 300
#define CLOSE_BTN_SIZE 40
int popup_x = (MAINSTREAM_WIDTH - POPUP_W) / 2;
int popup_y = (MAINSTREAM_HEIGHT - POPUP_H) / 2;

int fb_fd = 0;
char *fbp_hw = 0; 
char *fbp = 0;    
struct fb_var_screeninfo vinfo;
struct fb_fix_screeninfo finfo;

// =========================================================
// [3] 함수 전방 선언 
// =========================================================
static void *record_thread(void *arg_rec);
static void *playback_thread(void *arg_pb);
HD_RESULT pb_stop(VIDEO_PLAYBACK *pb);
HD_RESULT set_lv_cap_param(VIDEO_LIVEVIEW *lv, int div, int lv_tmnr);
HD_RESULT set_lv_vpe_param(VIDEO_LIVEVIEW *lv, int div);
HD_RESULT set_lv_lcd_param(VIDEO_LIVEVIEW *lv, int div);
HD_RESULT lv_start(VIDEO_LIVEVIEW *lv);
HD_RESULT lv_stop(VIDEO_LIVEVIEW *lv);
void apply_liveview_layout(void);
void handle_mouse_click(int x, int y);
void execute_menu_action(int item_index);

// =========================================================
// [4] 커서, 메뉴, 팝업, OSD 그리기
// =========================================================
const unsigned char* get_char_bitmap(char c) {
    static const unsigned char bmp_C[7] = {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E};
    static const unsigned char bmp_H[7] = {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11};
    static const unsigned char bmp_1[7] = {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E};
    static const unsigned char bmp_2[7] = {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F};
    static const unsigned char bmp_3[7] = {0x0E, 0x11, 0x01, 0x06, 0x01, 0x11, 0x0E};
    static const unsigned char bmp_4[7] = {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02};
    static const unsigned char bmp_R[7] = {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11};
    static const unsigned char bmp_E[7] = {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F};
    static const unsigned char bmp_P[7] = {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10};
    static const unsigned char bmp_L[7] = {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F};
    static const unsigned char bmp_A[7] = {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11};
    static const unsigned char bmp_Y[7] = {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04};
    static const unsigned char bmp_S[7] = {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E};
    static const unsigned char bmp_T[7] = {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04};
    static const unsigned char bmp_O[7] = {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E};
    static const unsigned char bmp_N[7] = {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11};
    static const unsigned char bmp_X[7] = {0x11, 0x0A, 0x04, 0x04, 0x0A, 0x11, 0x11};
    static const unsigned char bmp_M[7] = {0x11, 0x1B, 0x15, 0x11, 0x11, 0x11, 0x11};
    static const unsigned char bmp_U[7] = {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E};
    static const unsigned char bmp_I[7] = {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E};
    static const unsigned char bmp_dot[7]= {0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C};
    static const unsigned char bmp_space[7]={0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    
    switch(c) {
        case 'C': return bmp_C; case 'H': return bmp_H; case '1': return bmp_1;
        case '2': return bmp_2; case '3': return bmp_3; case '4': return bmp_4;
        case 'R': return bmp_R; case 'E': return bmp_E; case 'P': return bmp_P;
        case 'L': return bmp_L; case 'A': return bmp_A; case 'Y': return bmp_Y;
        case 'S': return bmp_S; case 'T': return bmp_T; case 'O': return bmp_O;
        case 'N': return bmp_N; case 'X': return bmp_X; case 'M': return bmp_M;
        case 'U': return bmp_U; case 'I': return bmp_I; case '.': return bmp_dot;
        default: return bmp_space;
    }
}

void draw_text(int start_x, int start_y, const char* str, int scale, unsigned int color32, unsigned short color16) {
    if (!fbp) return;

    for (int k = 0; str[k] != '\0'; k++) {
        const unsigned char* bmp = get_char_bitmap(str[k]);
        for (int j = 0; j < 7; j++) {
            for (int i = 0; i < 5; i++) {
                if (bmp[j] & (1 << (4 - i))) {
                    for (int dy = 0; dy < scale; dy++) {
                        for (int dx = 0; dx < scale; dx++) {
                            int px = start_x + (k * 6 * scale) + (i * scale) + dx;
                            int py = start_y + (j * scale) + dy;
                            if (px >= 0 && px < vinfo.xres && py >= 0 && py < vinfo.yres) {
                                long loc = (px + vinfo.xoffset) * (vinfo.bits_per_pixel / 8) + 
                                           (py + vinfo.yoffset) * finfo.line_length;
                                if (loc >= 0 && loc <= finfo.smem_len - 4) {
                                    if (vinfo.bits_per_pixel == 32) *((unsigned int*)(fbp + loc)) = color32;
                                    else if (vinfo.bits_per_pixel == 16) *((unsigned short*)(fbp + loc)) = color16;
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

void draw_menu(void) {
    if (!fbp) return;
    
    int item_count = (g_focused_ch == -1) ? 4 : 3; 
    int total_h = item_count * MENU_ITEM_H;

    unsigned int bg_color_normal = 0xD00044AA;  
    unsigned int bg_color_hover = 0xD0FFFF00;   
    unsigned int border_color = 0xFFFFFFFF;     
    unsigned short bg_16_normal = 0x8215; 
    unsigned short bg_16_hover = 0xFFE0;
    unsigned short border_16 = 0xFFFF;

    for (int j = menu_start_y; j < menu_start_y + total_h; j++) {
        int current_item = (j - menu_start_y) / MENU_ITEM_H;
        unsigned int current_bg32 = (current_item == current_hover_idx) ? bg_color_hover : bg_color_normal;
        unsigned short current_bg16 = (current_item == current_hover_idx) ? bg_16_hover : bg_16_normal;

        for (int i = menu_start_x; i < menu_start_x + MENU_W; i++) {
            if (i >= 0 && i < vinfo.xres && j >= 0 && j < vinfo.yres) {
                long loc = (i + vinfo.xoffset) * (vinfo.bits_per_pixel / 8) + (j + vinfo.yoffset) * finfo.line_length;
                if (loc >= 0 && loc <= finfo.smem_len - 4) {
                    int is_border = (i == menu_start_x || i == menu_start_x + MENU_W - 1 ||
                                     j == menu_start_y || j == menu_start_y + total_h - 1 ||
                                     (j - menu_start_y) % MENU_ITEM_H == 0);
                    
                    if (vinfo.bits_per_pixel == 32) *((unsigned int*)(fbp + loc)) = is_border ? border_color : current_bg32;
                    else if (vinfo.bits_per_pixel == 16) *((unsigned short*)(fbp + loc)) = is_border ? border_16 : current_bg16;
                }
            }
        }
    }

    // [핵심 수정] 투명화 오류 방지용 불투명 색상 설정
    unsigned int t_norm32 = 0xFFFFFFFF; // 일반 흰색
    unsigned short t_norm16 = 0xFFFF;
    unsigned int t_hov32 = 0xFF111111; // 32비트용 완전 검은색에 가까운 진한회색
    unsigned short t_hov16 = 0x8421;   // 16비트(ARGB1555)용 불투명 검정 (최상위 알파비트 1 포함)

    if (g_focused_ch == -1) {
        draw_text(menu_start_x + 10, menu_start_y + 10, "1.REC", 2, (current_hover_idx == 0) ? t_hov32 : t_norm32, (current_hover_idx == 0) ? t_hov16 : t_norm16);
        draw_text(menu_start_x + 10, menu_start_y + 50, "2.PLAY", 2, (current_hover_idx == 1) ? t_hov32 : t_norm32, (current_hover_idx == 1) ? t_hov16 : t_norm16);
        draw_text(menu_start_x + 10, menu_start_y + 90, "3.SET", 2, (current_hover_idx == 2) ? t_hov32 : t_norm32, (current_hover_idx == 2) ? t_hov16 : t_norm16);
        draw_text(menu_start_x + 10, menu_start_y + 130, "4.ETC", 2, (current_hover_idx == 3) ? t_hov32 : t_norm32, (current_hover_idx == 3) ? t_hov16 : t_norm16);
    } else {
        draw_text(menu_start_x + 10, menu_start_y + 10, "1.CTRL", 2, (current_hover_idx == 0) ? t_hov32 : t_norm32, (current_hover_idx == 0) ? t_hov16 : t_norm16);
        draw_text(menu_start_x + 10, menu_start_y + 50, "2.SET", 2, (current_hover_idx == 1) ? t_hov32 : t_norm32, (current_hover_idx == 1) ? t_hov16 : t_norm16);
        draw_text(menu_start_x + 10, menu_start_y + 90, "3.ETC", 2, (current_hover_idx == 2) ? t_hov32 : t_norm32, (current_hover_idx == 2) ? t_hov16 : t_norm16);
    }
}

void draw_popup(void) {
    if (!fbp) return;
    
    unsigned int bg_color = 0xFF0055CC; // 팝업창용 불투명 진한 파란색
    unsigned int border_color = 0xFFFFFFFF; 
    unsigned int x_color = 0xFFFF3333; 
    
    unsigned short bg_16 = 0x8215; // 팝업창용 불투명 파란색
    unsigned short x_16 = 0xF800;

    for (int j = popup_y; j < popup_y + POPUP_H; j++) {
        for (int i = popup_x; i < popup_x + POPUP_W; i++) {
            if (i >= 0 && i < vinfo.xres && j >= 0 && j < vinfo.yres) {
                long loc = (i + vinfo.xoffset) * (vinfo.bits_per_pixel / 8) + (j + vinfo.yoffset) * finfo.line_length;
                if (loc >= 0 && loc <= finfo.smem_len - 4) {
                    int is_border = (i == popup_x || i == popup_x + POPUP_W - 1 ||
                                     j == popup_y || j == popup_y + POPUP_H - 1);
                    int is_x_btn = (i >= popup_x + POPUP_W - CLOSE_BTN_SIZE && j <= popup_y + CLOSE_BTN_SIZE);
                    
                    if (vinfo.bits_per_pixel == 32) {
                        unsigned int c = bg_color;
                        if (is_x_btn) c = x_color;
                        if (is_border) c = border_color;
                        *((unsigned int*)(fbp + loc)) = c;
                    } else if (vinfo.bits_per_pixel == 16) {
                        *((unsigned short*)(fbp + loc)) = is_x_btn ? x_16 : (is_border ? 0xFFFF : bg_16);
                    }
                }
            }
        }
    }
    
    const char* popup_text = "";
    if (g_focused_ch == -1) {
        switch(g_last_clicked_menu) {
            case 0: popup_text = "1.REC"; break;
            case 1: popup_text = "2.PLAY"; break;
            case 2: popup_text = "3.SET"; break;
            case 3: popup_text = "4.ETC"; break;
        }
    } else {
        switch(g_last_clicked_menu) {
            case 0: popup_text = "1.CTRL"; break;
            case 1: popup_text = "2.SET"; break;
            case 2: popup_text = "3.ETC"; break;
        }
    }

    draw_text(popup_x + POPUP_W - CLOSE_BTN_SIZE + 12, popup_y + 10, "X", 3, 0xFFFFFFFF, 0xFFFF);
    
    int text_len = strlen(popup_text);
    int text_px_width = text_len * 24; 
    int text_start_x = popup_x + (POPUP_W - text_px_width) / 2;
    
    draw_text(text_start_x, popup_y + POPUP_H / 2 - 20, popup_text, 4, 0xFFFFFFFF, 0xFFFF);
}

#define CURSOR_W 12
#define CURSOR_H 19
static const unsigned char cursor_mask[CURSOR_H][CURSOR_W] = {
    {1,0,0,0,0,0,0,0,0,0,0,0}, {1,1,0,0,0,0,0,0,0,0,0,0}, {1,1,1,0,0,0,0,0,0,0,0,0},
    {1,1,1,1,0,0,0,0,0,0,0,0}, {1,1,1,1,1,0,0,0,0,0,0,0}, {1,1,1,1,1,1,0,0,0,0,0,0},
    {1,1,1,1,1,1,1,0,0,0,0,0}, {1,1,1,1,1,1,1,1,0,0,0,0}, {1,1,1,1,1,1,1,1,1,0,0,0},
    {1,1,1,1,1,1,1,1,1,1,0,0}, {1,1,1,1,1,1,1,1,1,1,1,0}, {1,1,1,1,1,1,0,0,0,0,0,0},
    {1,1,0,0,0,1,1,0,0,0,0,0}, {1,0,0,0,0,1,1,0,0,0,0,0}, {0,0,0,0,0,0,1,1,0,0,0,0},
    {0,0,0,0,0,0,1,1,0,0,0,0}, {0,0,0,0,0,0,0,1,1,0,0,0}, {0,0,0,0,0,0,0,1,1,0,0,0},
    {0,0,0,0,0,0,0,0,0,0,0,0}
};

void draw_cursor(int x, int y) {
    if (!fbp) return;
    int i, j, dx, dy;
    unsigned int pixel_color = 0xFFFFFFFF; 
    unsigned short color16 = 0xFFFF;           
    int scale = 2; 

    for (j = 0; j < CURSOR_H; j++) {
        for (i = 0; i < CURSOR_W; i++) {
            if (cursor_mask[j][i] == 1) {
                for (dy = 0; dy < scale; dy++) {
                    for (dx = 0; dx < scale; dx++) {
                        int draw_x = x + (i * scale) + dx;
                        int draw_y = y + (j * scale) + dy;
                        if (draw_x >= 0 && draw_x < vinfo.xres && draw_y >= 0 && draw_y < vinfo.yres) {
                            long location = (draw_x + vinfo.xoffset) * (vinfo.bits_per_pixel / 8) +
                                            (draw_y + vinfo.yoffset) * finfo.line_length;
                            if (location >= 0 && location <= (finfo.smem_len - 4)) {
                                if (vinfo.bits_per_pixel == 32) *((unsigned int*)(fbp + location)) = pixel_color;
                                else if (vinfo.bits_per_pixel == 16) *((unsigned short*)(fbp + location)) = color16;
                            }
                        }
                    }
                }
            }
        }
    }
}

// =========================================================
// [5] 스레드: 마우스 입력 처리
// =========================================================
void* mouse_input_thread(void* arg) {
    fb_fd = open("/dev/fb1", O_RDWR);
    if (fb_fd >= 0) ioctl(fb_fd, FBIOBLANK, FB_BLANK_UNBLANK);
    else fb_fd = open("/dev/fb0", O_RDWR);

    if (fb_fd >= 0) {
        ioctl(fb_fd, FBIOGET_FSCREENINFO, &finfo);
        ioctl(fb_fd, FBIOGET_VSCREENINFO, &vinfo);
        fbp_hw = (char *)mmap(0, finfo.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb_fd, 0);
        
        if (fbp_hw == (char *)-1) fbp_hw = NULL;
        else {
            fbp = malloc(finfo.smem_len);
            if (!fbp) fbp = fbp_hw; 
            else memset(fbp, 0, finfo.smem_len);
            
            memset(fbp_hw, 0, finfo.smem_len);
            mouse_x = MAINSTREAM_WIDTH / 2;
            mouse_y = MAINSTREAM_HEIGHT / 2;
        }
    }

    int fd = open("/dev/input/event0", O_RDONLY | O_NONBLOCK);
    if (fd < 0) return NULL;

    struct input_event ev;
    static long long last_click_ms = 0;
    static long long last_rclick_ms = 0;
    int needs_redraw = 1;

    while(1) {
        int event_happened = 0;
        
        while(read(fd, &ev, sizeof(struct input_event)) > 0) {
            if(ev.type == EV_REL) {
                if(ev.code == REL_X) mouse_x += ev.value;
                else if(ev.code == REL_Y) mouse_y += ev.value;
                event_happened = 1;
            }
            else if (ev.type == EV_KEY) {
                struct timeval tv_now;
                gettimeofday(&tv_now, NULL);
                long long now_ms = (long long)tv_now.tv_sec * 1000 + (tv_now.tv_usec / 1000);

                if (ev.code == BTN_LEFT && ev.value == 1) { 
                    if (now_ms - last_click_ms >= 300) { 
                        if (popup_visible) {
                            if (mouse_x >= popup_x + POPUP_W - CLOSE_BTN_SIZE && mouse_x <= popup_x + POPUP_W &&
                                mouse_y >= popup_y && mouse_y <= popup_y + CLOSE_BTN_SIZE) {
                                popup_visible = 0;
                                g_layout_changed = 1;
                            }
                        } else if (menu_visible) {
                            if (current_hover_idx != -1) {
                                menu_visible = 0; 
                                popup_visible = 1;
                                g_last_clicked_menu = current_hover_idx; 
                                execute_menu_action(current_hover_idx);
                            } else {
                                menu_visible = 0; 
                            }
                            g_layout_changed = 1; 
                        } else {
                            handle_mouse_click(mouse_x, mouse_y); 
                        }
                        last_click_ms = now_ms;
                        event_happened = 1;
                    }
                }
                else if (ev.code == BTN_RIGHT && ev.value == 1) {
                    if (now_ms - last_rclick_ms >= 300) {
                        if (!popup_visible) { 
                            if (menu_visible) {
                                menu_visible = 0; 
                            } else {
                                menu_visible = 1; 
                                menu_start_x = mouse_x;
                                menu_start_y = mouse_y;
                                
                                int item_count = (g_focused_ch == -1) ? 4 : 3;
                                if (menu_start_x + MENU_W > MAINSTREAM_WIDTH) menu_start_x = MAINSTREAM_WIDTH - MENU_W;
                                if (menu_start_y + (item_count * MENU_ITEM_H) > MAINSTREAM_HEIGHT) 
                                    menu_start_y = MAINSTREAM_HEIGHT - (item_count * MENU_ITEM_H);
                            }
                            g_layout_changed = 1; 
                        }
                        last_rclick_ms = now_ms;
                        event_happened = 1;
                    }
                }
            }
        }
        
        int max_x = MAINSTREAM_WIDTH;
        int max_y = MAINSTREAM_HEIGHT; 
        if (mouse_x < 0) mouse_x = 0;
        if (mouse_x >= max_x) mouse_x = max_x - 1;
        if (mouse_y < 0) mouse_y = 0;
        if (mouse_y >= max_y) mouse_y = max_y - 1; 

        int new_hover = -1;
        if (menu_visible) {
            int item_count = (g_focused_ch == -1) ? 4 : 3;
            if (mouse_x >= menu_start_x && mouse_x < menu_start_x + MENU_W &&
                mouse_y >= menu_start_y && mouse_y < menu_start_y + (item_count * MENU_ITEM_H)) {
                new_hover = (mouse_y - menu_start_y) / MENU_ITEM_H;
            }
        }
        
        if (new_hover != current_hover_idx) {
            current_hover_idx = new_hover;
            needs_redraw = 1; 
        }

        if (g_layout_changed || event_happened) {
            needs_redraw = 1;
            g_layout_changed = 0;
        }

        if (fbp != NULL && needs_redraw) {
            memset(fbp, 0, finfo.smem_len); 

            int font_scale = 4;
            if (g_focused_ch == -1) {
                draw_text(50, 50, "CH 1", font_scale, 0xFFFFFFFF, 0xFFFF);
                draw_text(MAINSTREAM_WIDTH/2 + 50, 50, "CH 2", font_scale, 0xFFFFFFFF, 0xFFFF);
                draw_text(50, MAINSTREAM_HEIGHT/2 + 50, "CH 3", font_scale, 0xFFFFFFFF, 0xFFFF);
                draw_text(MAINSTREAM_WIDTH/2 + 50, MAINSTREAM_HEIGHT/2 + 50, "CH 4", font_scale, 0xFFFFFFFF, 0xFFFF);
            } else {
                char buf[10];
                sprintf(buf, "CH %d", g_focused_ch + 1);
                draw_text(50, 50, buf, font_scale, 0xFFFFFFFF, 0xFFFF);
            }

            if (menu_visible) draw_menu();
            if (popup_visible) draw_popup();
            
            draw_cursor(mouse_x, mouse_y);

            int dummy = 0;
            if (ioctl(fb_fd, FBIO_WAITFORVSYNC, &dummy) < 0) usleep(16000);

            if (fbp != fbp_hw) memcpy(fbp_hw, fbp, finfo.smem_len);
            needs_redraw = 0;
        }
        
        usleep(10000); 
    }
    close(fd);
    return NULL;
}

// =========================================================
// [6] 메뉴 실행 및 레이아웃 제어 함수
// =========================================================
void execute_menu_action(int item_index) {
    if (g_focused_ch == -1) {
        switch (item_index) {
            case 0: printf("\n>>> [4CH] Record selected! <<<\n"); break;
            case 1: printf("\n>>> [4CH] Playback selected! <<<\n"); break;
            case 2: printf("\n>>> [4CH] Settings selected! <<<\n"); break;
            case 3: printf("\n>>> [4CH] Misc selected! <<<\n"); break;
        }
    } else {
        switch (item_index) {
            case 0: printf("\n>>> [CH%d] Control selected! <<<\n", g_focused_ch + 1); break;
            case 1: printf("\n>>> [CH%d] Settings selected! <<<\n", g_focused_ch + 1); break;
            case 2: printf("\n>>> [CH%d] Misc selected! <<<\n", g_focused_ch + 1); break;
        }
    }
}

void apply_liveview_layout(void) {
    int div = (g_focused_ch == -1) ? 2 : 1;
    pb_stop(&g_pb);
    set_lv_cap_param(&g_lv, div, g_lv_tmnr);
    set_lv_vpe_param(&g_lv, div);
    set_lv_lcd_param(&g_lv, div);
    lv_start(&g_lv);
}

void handle_mouse_click(int x, int y) {
    if (g_focused_ch >= 0) {
        g_focused_ch = -1; 
    } else {
        int w = MAINSTREAM_WIDTH;
        int h = MAINSTREAM_HEIGHT;
        if (x < w/2 && y < h/2) g_focused_ch = 0;
        else if (x >= w/2 && y < h/2) g_focused_ch = 1;
        else if (x < w/2 && y >= h/2) g_focused_ch = 2;
        else g_focused_ch = 3;
    }
    g_layout_changed = 1; 
    apply_liveview_layout();
}

// =========================================================
// [7] SDK 영상 처리 관련 구현부
// =========================================================
HD_RESULT get_lv_cap_caps(VIDEO_LIVEVIEW *lv) {
	int i; HD_RESULT ret = HD_OK;
	for (i = 0; i < dvr_lv_bitstream_num; i++) {
		ret = hd_videocap_get(lv->lv_cap_list[i], HD_VIDEOCAP_PARAM_SYSCAPS, &lv->cap_syscaps[i]);
		if (ret != HD_OK) return ret;
	}
	return ret;
}

HD_RESULT get_rec_cap_caps(VIDEO_RECORD *rec) {
	int i; HD_RESULT ret = HD_OK;
	for (i = 0; i < dvr_lv_bitstream_num; i++) {
		ret = hd_videocap_get(rec->rec_cap_list[i], HD_VIDEOCAP_PARAM_SYSCAPS, &rec->cap_syscaps[i]);
		if (ret != HD_OK) return ret;
	}
	return ret;
}

HD_RESULT get_lv_lcd_caps(VIDEO_LIVEVIEW *lv) {
	HD_RESULT ret;
	ret = hd_videoout_open(0, HD_VIDEOOUT_0_CTRL, &lv->video_out_ctrl);
	if (ret != HD_OK) return ret;
	ret = hd_videoout_get(lv->video_out_ctrl, HD_VIDEOOUT_PARAM_SYSCAPS, &lv->lcd_syscaps);
	if (ret != HD_OK) return ret;
	hd_videoout_close(lv->video_out_ctrl);
	return ret;
}

HD_RESULT get_pb_lcd_caps(VIDEO_PLAYBACK *pb) {
	HD_RESULT ret;
	ret = hd_videoout_open(0, HD_VIDEOOUT_0_CTRL, &pb->video_out_ctrl);
	if (ret != HD_OK) return ret;
	ret = hd_videoout_get(pb->video_out_ctrl, HD_VIDEOOUT_PARAM_SYSCAPS, &pb->lcd_syscaps);
	if (ret != HD_OK) return ret;
	hd_videoout_close(pb->video_out_ctrl);
	return ret;
}

HD_RESULT set_lv_cap_param(VIDEO_LIVEVIEW *lv, int div, int lv_tmnr) {
	int i; HD_RESULT ret = HD_OK;
	HD_VIDEOCAP_PATH_CONFIG cap_config; HD_VIDEOCAP_OUT cap_out = {0};
	for (i = 0; i < dvr_lv_bitstream_num; i++) {
		memset(&cap_config, 0x0, sizeof(HD_VIDEOCAP_PATH_CONFIG));
		cap_config.data_pool[0].mode = HD_VIDEOCAP_POOL_ENABLE;
		cap_config.data_pool[0].ddr_id = 0;
		cap_config.data_pool[0].counts = HD_VIDEOCAP_SET_COUNT(5, 0);
		cap_config.data_pool[1].mode = HD_VIDEOCAP_POOL_DISABLE;
		cap_config.data_pool[2].mode = HD_VIDEOCAP_POOL_DISABLE;
		cap_config.data_pool[3].mode = HD_VIDEOCAP_POOL_DISABLE;

		ret = hd_videocap_set(lv->lv_cap_list[i], HD_VIDEOCAP_PARAM_PATH_CONFIG, &cap_config);
		if (ret != HD_OK) break;

		cap_out.dim.w = lv->lcd_syscaps.input_dim.w / div;
		cap_out.dim.h = lv->lcd_syscaps.input_dim.h / div;
		cap_out.pxlfmt = HD_VIDEO_PXLFMT_YUV420_NVX3;
		cap_out.frc = HD_VIDEO_FRC_RATIO(1, 1);
		ret = hd_videocap_set(lv->lv_cap_list[i], HD_VIDEOCAP_PARAM_OUT, &cap_out);
		if (ret != HD_OK) break;
	}
	return ret;
}

HD_RESULT set_lv_vpe_param(VIDEO_LIVEVIEW *lv, int div) {
	int i; HD_RESULT ret = HD_OK;
	HD_VIDEOPROC_DEV_CONFIG vpe_config; HD_VIDEOPROC_OUT vpe_out; HD_FB_FMT fb_fmt;

	fb_fmt.fb_id = HD_FB0;
	if (hd_videoout_get(lv->video_out_ctrl, HD_VIDEOOUT_PARAM_FB_FMT, &fb_fmt) != HD_OK) return ret;
	
	for (i = 0; i < dvr_lv_bitstream_num; i++) {
		memset(&vpe_config, 0x0, sizeof(HD_VIDEOPROC_DEV_CONFIG));
		vpe_config.data_pool[0].mode = HD_VIDEOPROC_POOL_ENABLE;
		vpe_config.data_pool[0].ddr_id = 0;
		vpe_config.data_pool[0].counts = HD_VIDEOPROC_SET_COUNT(4, 0);
		vpe_config.data_pool[1].mode = HD_VIDEOPROC_POOL_DISABLE;
		vpe_config.data_pool[2].mode = HD_VIDEOPROC_POOL_DISABLE;
		vpe_config.data_pool[3].mode = HD_VIDEOPROC_POOL_DISABLE;
		ret = hd_videoproc_set(lv->lv_vpe_list[i], HD_VIDEOPROC_PARAM_DEV_CONFIG, &vpe_config);
		if (ret != HD_OK) break;
		if (g_focused_ch == -1) { 
		    vpe_out.rect.x = (i % div) * (lv->lcd_syscaps.input_dim.w / div);
		    vpe_out.rect.y = (i / div) * (lv->lcd_syscaps.input_dim.h / div);
		    vpe_out.rect.w = (lv->lcd_syscaps.input_dim.w / div);
		    vpe_out.rect.h = (lv->lcd_syscaps.input_dim.h / div);
		} else { 
            if (i == g_focused_ch) {
                vpe_out.rect.x = 0; vpe_out.rect.y = 0;
                vpe_out.rect.w = lv->lcd_syscaps.input_dim.w;
                vpe_out.rect.h = lv->lcd_syscaps.input_dim.h;
            } else {
                vpe_out.rect.x = 0; vpe_out.rect.y = 0;
                vpe_out.rect.w = 16; vpe_out.rect.h = 16;
            }
        }
		vpe_out.bg.w = lv->lcd_syscaps.input_dim.w;
		vpe_out.bg.h = lv->lcd_syscaps.input_dim.h;
		vpe_out.pxlfmt = fb_fmt.fmt;
		vpe_out.dir = HD_VIDEO_DIR_NONE;
		ret = hd_videoproc_set(lv->lv_vpe_list[i], HD_VIDEOPROC_PARAM_OUT, &vpe_out);
		if (ret != HD_OK) break;
	}
	return ret;
}

HD_RESULT set_lv_lcd_param(VIDEO_LIVEVIEW *lv, int div) {
	int i; HD_RESULT ret = HD_OK; HD_VIDEOOUT_WIN_ATTR win;
	for (i = 0; i < dvr_lv_bitstream_num; i++) {
        if (g_focused_ch == -1) { 
		    win.rect.x = (i % div) * (lv->lcd_syscaps.input_dim.w / div);
		    win.rect.y = (i / div) * (lv->lcd_syscaps.input_dim.h / div);
		    win.rect.w = lv->lcd_syscaps.input_dim.w / div;
		    win.rect.h = lv->lcd_syscaps.input_dim.h / div;
		    if (i >= (div * div)) win.visible = 0; else win.visible = 1;
		} else { 
            win.rect.x = 0; win.rect.y = 0;
            win.rect.w = lv->lcd_syscaps.input_dim.w;
            win.rect.h = lv->lcd_syscaps.input_dim.h;
            if (i == g_focused_ch) win.visible = 1; else win.visible = 0;
		}
		ret = hd_videoout_set(lv->lv_lcd_list[i], HD_VIDEOOUT_PARAM_IN_WIN_ATTR, &win);
		if (ret != HD_OK) break;
	}
	return ret;
}

HD_RESULT set_lv_tmnr_motion_buffer(VIDEO_LIVEVIEW *lv) {
	HD_COMMON_MEM_POOL_INFO mem_info;
	mem_info.type = HD_COMMON_MEM_TMNR_MOTION_POOL;
	mem_info.ddr_id = DDR_ID0;
	if (hd_common_mem_get(HD_COMMON_MEM_PARAM_POOL_CONFIG, (VOID *)&mem_info) != HD_OK) return HD_ERR_NG;
	lv->tmnr_motion_ddr_id = mem_info.ddr_id;
	lv->tmnr_motion_blk_size = mem_info.blk_size;
	lv->tmnr_motion_count = mem_info.blk_cnt;
	lv->tmnr_motion_start = (UINT32)mem_info.start_addr;
	return HD_OK;
}

HD_RESULT set_rec_cap_param(VIDEO_RECORD *rec) {
	int i; HD_RESULT ret = HD_OK;
	HD_VIDEOCAP_PATH_CONFIG cap_config; HD_VIDEOCAP_OUT cap_out = {0};
	for (i = 0; i < dvr_rec_bitstream_num; i++) {
		memset(&cap_config, 0x0, sizeof(HD_VIDEOCAP_PATH_CONFIG));
		cap_config.data_pool[0].mode = HD_VIDEOCAP_POOL_ENABLE;
		cap_config.data_pool[0].ddr_id = 0;
		if (ENC_FRAME_RATE == 30) cap_config.data_pool[0].counts = HD_VIDEOCAP_SET_COUNT(4, 0);
		else cap_config.data_pool[0].counts = HD_VIDEOCAP_SET_COUNT(2, 0);
		cap_config.data_pool[1].mode = HD_VIDEOCAP_POOL_DISABLE;
		cap_config.data_pool[2].mode = HD_VIDEOCAP_POOL_DISABLE;
		cap_config.data_pool[3].mode = HD_VIDEOCAP_POOL_DISABLE;

		ret = hd_videocap_set(rec->rec_cap_list[i], HD_VIDEOCAP_PARAM_PATH_CONFIG, &cap_config);
		if (ret != HD_OK) break;
		ret = hd_videocap_set(rec->rec_cap_list[i + dvr_rec_bitstream_num], HD_VIDEOCAP_PARAM_PATH_CONFIG, &cap_config);
		if (ret != HD_OK) break;

		if (rec->enc_width[i] > rec->cap_syscaps[i].max_dim.w) rec->enc_width[i] = rec->cap_syscaps[i].max_dim.w;
		if (rec->enc_height[i] > rec->cap_syscaps[i].max_dim.h) rec->enc_height[i] = rec->cap_syscaps[i].max_dim.h;
		cap_out.dim.w = rec->enc_width[i];
		cap_out.dim.h = rec->enc_height[i];
		cap_out.pxlfmt = HD_VIDEO_PXLFMT_YUV420_NVX3;
		if (rec->cap_syscaps[i].max_frame_rate >= ENC_FRAME_RATE) cap_out.frc = HD_VIDEO_FRC_RATIO(ENC_FRAME_RATE, rec->cap_syscaps[i].max_frame_rate);
		else cap_out.frc = HD_VIDEO_FRC_RATIO(1, 1);
		
		ret = hd_videocap_set(rec->rec_cap_list[i], HD_VIDEOCAP_PARAM_OUT, &cap_out);
		if (ret != HD_OK) return ret;

		cap_out.dim.w = rec->enc_width[i + dvr_rec_bitstream_num];
		cap_out.dim.h = rec->enc_height[i + dvr_rec_bitstream_num];
		cap_out.pxlfmt = HD_VIDEO_PXLFMT_YUV420_NVX3;
		if (rec->cap_syscaps[i].max_frame_rate >= ENC_FRAME_RATE) cap_out.frc = HD_VIDEO_FRC_RATIO(ENC_FRAME_RATE, rec->cap_syscaps[i].max_frame_rate);
		else cap_out.frc = HD_VIDEO_FRC_RATIO(1, 1);
		
		ret = hd_videocap_set(rec->rec_cap_list[i + dvr_rec_bitstream_num], HD_VIDEOCAP_PARAM_OUT, &cap_out);
		if (ret != HD_OK) return ret;
	}
	return ret;
}

#ifdef CONFIG_OSG
static HD_RESULT set_enc_stamp_param(HD_PATH_ID stamp_path_id, STAMP_INFO *p_stamp, int ch_id) {
	HD_OSG_STAMP_IMG img; HD_OSG_STAMP_ATTR attr; HD_RESULT ret = HD_OK;
	img.p_addr = p_stamp->pa;
	img.dim.w = p_stamp->dim.w;
	img.dim.h = p_stamp->dim.h;
	img.fmt = HD_VIDEO_PXLFMT_ARGB1555;
	ret = hd_videoenc_set(stamp_path_id, HD_VIDEOENC_PARAM_IN_STAMP_IMG, &img);
	if (HD_OK != ret) return ret;

	attr.align_type = HD_OSG_ALIGN_TYPE_TOP_LEFT;
	attr.alpha = 3;
	attr.position.x = 50;
	attr.position.y = 50;
	attr.gcac_enable = 0;
	attr.gcac_blk_width = 64;
	attr.gcac_blk_height = 32;

	ret = hd_videoenc_set(stamp_path_id, HD_VIDEOENC_PARAM_IN_STAMP_ATTR, &attr);
	if (HD_OK != ret) return HD_ERR_SYS;

	return ret;
}
#endif

HD_RESULT set_enc_param(VIDEO_RECORD *rec, STAMP_INFO *stamp) {
	int i; HD_RESULT ret = HD_OK;
	HD_VIDEOENC_PATH_CONFIG enc_config; HD_VIDEOENC_IN video_in_param;
	HD_VIDEOENC_OUT enc_param; HD_H26XENC_RATE_CONTROL rc_param;
	for (i = 0; i < dvr_rec_bitstream_num; i++) {
		memset(&enc_config, 0, sizeof(enc_config));
		enc_config.data_pool[0].mode = HD_VIDEOENC_POOL_ENABLE;
		enc_config.data_pool[0].ddr_id = 0;
		enc_config.data_pool[0].counts = HD_VIDEOENC_SET_COUNT(7, 0);
		enc_config.data_pool[1].mode = HD_VIDEOENC_POOL_DISABLE;
		enc_config.data_pool[2].mode = HD_VIDEOENC_POOL_DISABLE;
		enc_config.data_pool[3].mode = HD_VIDEOENC_POOL_DISABLE;

		ret = hd_videoenc_set(rec->rec_enc_list[i], HD_VIDEOENC_PARAM_PATH_CONFIG, &enc_config);
		if (ret != HD_OK) break;
		ret = hd_videoenc_set(rec->rec_enc_list[i + dvr_rec_bitstream_num], HD_VIDEOENC_PARAM_PATH_CONFIG, &enc_config);
		if (ret != HD_OK) break;

		memset(&video_in_param, 0, sizeof(video_in_param));
		video_in_param.dim.w = rec->enc_width[i];
		video_in_param.dim.h = rec->enc_height[i];
		video_in_param.pxl_fmt = HD_VIDEO_PXLFMT_YUV420_NVX3;
		ret = hd_videoenc_set(rec->rec_enc_list[i], HD_VIDEOENC_PARAM_IN, &video_in_param);
		if (ret != HD_OK) break;

#ifdef CONFIG_OSG
		if (set_enc_stamp_param(rec->rec_stamp_list[i], stamp, i) != HD_OK) break;
#endif
		video_in_param.dim.w = rec->enc_width[i + dvr_rec_bitstream_num];;
		video_in_param.dim.h = rec->enc_height[i + dvr_rec_bitstream_num];
		video_in_param.pxl_fmt = HD_VIDEO_PXLFMT_YUV420_NVX3;
		ret = hd_videoenc_set(rec->rec_enc_list[i + dvr_rec_bitstream_num], HD_VIDEOENC_PARAM_IN, &video_in_param);
		if (ret != HD_OK) break;
#ifdef CONFIG_OSG
		if (set_enc_stamp_param(rec->rec_stamp_list[i + dvr_rec_bitstream_num], stamp, i) != HD_OK) break;
#endif
		hd_videoenc_get(rec->rec_enc_list[i], HD_VIDEOENC_PARAM_OUT_ENC_PARAM, &enc_param);

#ifdef CONFIG_ENCODE_H264
		enc_param.codec_type = HD_CODEC_TYPE_H264;
		enc_param.h26x.gop_num = 60; 
		enc_param.h26x.svc_layer = HD_SVC_2X;
#else
		enc_param.codec_type = HD_CODEC_TYPE_H265;
		enc_param.h26x.gop_num = 60;
		enc_param.h26x.svc_layer = HD_SVC_2X;
		enc_param.h26x.profile = HD_H265E_MAIN_PROFILE;
		enc_param.h26x.level_idc = HD_H265E_LEVEL_4_1;
		enc_param.h26x.entropy_mode = HD_H265E_CABAC_CODING;
#endif

		ret = hd_videoenc_set(rec->rec_enc_list[i], HD_VIDEOENC_PARAM_OUT_ENC_PARAM, &enc_param);
		if (ret != HD_OK) break;
		ret = hd_videoenc_set(rec->rec_enc_list[i + dvr_rec_bitstream_num], HD_VIDEOENC_PARAM_OUT_ENC_PARAM, &enc_param);
		if (ret != HD_OK) break;

		hd_videoenc_get(rec->rec_enc_list[i], HD_VIDEOENC_PARAM_OUT_RATE_CONTROL, &rc_param);
		rc_param.rc_mode = HD_RC_MODE_CBR;
		rc_param.cbr.frame_rate_base = ENC_FRAME_RATE; 
		rc_param.cbr.frame_rate_incr = 1;
		rc_param.cbr.init_i_qp = rc_param.cbr.init_p_qp = 31;
		rc_param.cbr.max_i_qp = rc_param.cbr.max_p_qp = 51;
		rc_param.cbr.min_i_qp = rc_param.cbr.min_p_qp = 15;
		rc_param.cbr.bitrate = 4096 * 1024;
		ret = hd_videoenc_set(rec->rec_enc_list[i], HD_VIDEOENC_PARAM_OUT_RATE_CONTROL, &rc_param);
		if (ret != HD_OK) break;
		rc_param.cbr.bitrate = 512 * 1024;
		ret = hd_videoenc_set(rec->rec_enc_list[i + dvr_rec_bitstream_num], HD_VIDEOENC_PARAM_OUT_RATE_CONTROL, &rc_param);
		if (ret != HD_OK) break;
	}
	return ret;
}

HD_RESULT set_pb_vpe_param(VIDEO_PLAYBACK *pb, int div) {
	int i; HD_RESULT ret = HD_OK;
	HD_VIDEOPROC_DEV_CONFIG vpe_config; HD_VIDEOPROC_OUT proc_out; HD_FB_FMT fb_fmt;
	fb_fmt.fb_id = HD_FB0;
	if (hd_videoout_get(pb->video_out_ctrl, HD_VIDEOOUT_PARAM_FB_FMT, &fb_fmt) != HD_OK) return ret;
	
	memset(&vpe_config, 0x0, sizeof(HD_VIDEOPROC_DEV_CONFIG));
	for (i = 0; i < dvr_pb_bitstream_num; i++) {
		vpe_config.data_pool[0].mode = HD_VIDEOPROC_POOL_ENABLE;
		vpe_config.data_pool[0].ddr_id = 0;
		vpe_config.data_pool[0].counts = HD_VIDEOPROC_SET_COUNT(3, 0);
		vpe_config.data_pool[1].mode = HD_VIDEOPROC_POOL_DISABLE;
		vpe_config.data_pool[2].mode = HD_VIDEOPROC_POOL_DISABLE;
		vpe_config.data_pool[3].mode = HD_VIDEOPROC_POOL_DISABLE;

		ret = hd_videoproc_set(pb->pb_vpe_list[i], HD_VIDEOPROC_PARAM_DEV_CONFIG, &vpe_config);
		if (ret != HD_OK) break;

		proc_out.rect.x = (i % div) * (pb->lcd_syscaps.input_dim.w / div);
		proc_out.rect.y = (i / div) * (pb->lcd_syscaps.input_dim.h / div);
		proc_out.rect.w = pb->lcd_syscaps.input_dim.w / div;
		proc_out.rect.h = pb->lcd_syscaps.input_dim.h / div;
		proc_out.bg.w = pb->lcd_syscaps.input_dim.w;
		proc_out.bg.h = pb->lcd_syscaps.input_dim.h;
		proc_out.pxlfmt = fb_fmt.fmt;
		proc_out.dir = HD_VIDEO_DIR_NONE;
		ret = hd_videoproc_set(pb->pb_vpe_list[i], HD_VIDEOPROC_PARAM_OUT, &proc_out);
		if (ret != HD_OK) break;
	}
	return ret;
}

HD_RESULT set_dec_param(VIDEO_PLAYBACK *pb, int div, int is_h265) {
	int i; HD_RESULT ret = HD_OK; HD_VIDEODEC_PATH_CONFIG dec_config;
	for (i = 0; i < dvr_pb_bitstream_num; i++) {
		memset(&dec_config, 0x0, sizeof(HD_VIDEODEC_PATH_CONFIG));
		dec_config.max_mem.codec_type = (is_h265 == 1) ? HD_CODEC_TYPE_H265 : HD_CODEC_TYPE_H264;
		dec_config.max_mem.dim.w = MAINSTREAM_WIDTH;
		dec_config.max_mem.dim.h = MAINSTREAM_HEIGHT;
		dec_config.max_mem.frame_rate = PB_FRAME_RATE;
		dec_config.max_mem.bs_counts = 7;
		dec_config.max_mem.max_ref_num = 1;
		dec_config.max_mem.max_bitrate = 3 * 1024 * 1024;
		dec_config.data_pool[0].mode = HD_VIDEODEC_POOL_ENABLE;
		dec_config.data_pool[0].ddr_id = 0;
		dec_config.data_pool[0].counts = HD_VIDEODEC_SET_COUNT(4, 0);
		dec_config.data_pool[0].max_counts = HD_VIDEODEC_SET_COUNT(3, 0);
		dec_config.data_pool[1].mode = HD_VIDEODEC_POOL_ENABLE;
		dec_config.data_pool[1].ddr_id = 0;
		dec_config.data_pool[1].counts = HD_VIDEODEC_SET_COUNT(4, 0);
		dec_config.data_pool[1].max_counts = HD_VIDEODEC_SET_COUNT(3, 0);
		dec_config.data_pool[2].mode = HD_VIDEODEC_POOL_DISABLE;
		dec_config.data_pool[3].mode = HD_VIDEODEC_POOL_DISABLE;

		ret = hd_videodec_set(pb->pb_dec_list[i], HD_VIDEODEC_PARAM_PATH_CONFIG, &dec_config);
		if (ret != HD_OK) break;
	}
	return ret;
}

HD_RESULT set_pb_lcd_param(VIDEO_PLAYBACK *pb, int div) {
	int i; HD_RESULT ret = HD_OK; HD_VIDEOOUT_WIN_ATTR win;
	for (i = 0; i < dvr_pb_bitstream_num; i++) {
		win.rect.x = (i % div) * (pb->lcd_syscaps.input_dim.w / div);
		win.rect.y = (i / div) * (pb->lcd_syscaps.input_dim.h / div);
		win.rect.w = pb->lcd_syscaps.input_dim.w / div;
		win.rect.h = pb->lcd_syscaps.input_dim.h / div;
		if (i >= (div * div)) win.visible = 0; else win.visible = 1;
		ret = hd_videoout_set(pb->pb_lcd_list[i], HD_VIDEOOUT_PARAM_IN_WIN_ATTR, &win);
		if (ret != HD_OK) break;
	}
	return ret;
}

HD_RESULT set_lv_tmnr_param(VIDEO_LIVEVIEW *lv, int is_tmnr) {
	int i; HD_RESULT ret = HD_OK;
	VENDOR_VIDEO_PARAM_TMNR_EXT tmnr; VENDOR_VIDEO_PARAM_TMNR_MOTION_BUF tmnr_motion_buf;
	for (i = 0; i < dvr_lv_bitstream_num; i++) {
		vendor_video_init(lv->lv_vpe_list[i]);
		if (is_tmnr) {
			tmnr_motion_buf.ddr_id = lv->tmnr_motion_ddr_id;
			tmnr_motion_buf.p_start_pa = (UINT32 *)(lv->tmnr_motion_start + (i * lv->tmnr_motion_blk_size));
			tmnr_motion_buf.size = lv->tmnr_motion_blk_size;
		} else {
			tmnr_motion_buf.ddr_id = 0; tmnr_motion_buf.p_start_pa = 0; tmnr_motion_buf.size = 0;
		}
		vendor_video_set(lv->lv_vpe_list[i], VENDOR_VIDEO_TMNR_MOTION_BUF, &tmnr_motion_buf);
		if (HD_OK != (ret = vendor_video_get(lv->lv_vpe_list[i], VENDOR_VIDEO_TMNR_CTRL, &tmnr))) goto exit_set_lv_tmnr;
		tmnr.tmnr_en = is_tmnr;
		if (HD_OK != (vendor_video_set(lv->lv_vpe_list[i], VENDOR_VIDEO_TMNR_CTRL, &tmnr))) goto exit_set_lv_tmnr;
		vendor_video_uninit(lv->lv_vpe_list[i]);
	}
exit_set_lv_tmnr: return ret;
}

HD_RESULT set_rec_tmnr_param(VIDEO_RECORD *rec, int is_tmnr) {
	int i; HD_RESULT ret = HD_OK; VENDOR_VIDEO_PARAM_TMNR_EXT tmnr;
	vendor_video_init(rec->rec_enc_list[0]);
	for (i = 0; i < dvr_rec_bitstream_num; i++) {
		if ((ret = vendor_video_get(rec->rec_enc_list[i], VENDOR_VIDEO_TMNR_CTRL, &tmnr)) != HD_OK) goto exit_set_rec_tmnr;
		tmnr.tmnr_en = is_tmnr;
		if ((vendor_video_set(rec->rec_enc_list[i], VENDOR_VIDEO_TMNR_CTRL, &tmnr)) != HD_OK) goto exit_set_rec_tmnr;
		if ((ret = vendor_video_get(rec->rec_enc_list[i + dvr_rec_bitstream_num], VENDOR_VIDEO_TMNR_CTRL, &tmnr)) != HD_OK) goto exit_set_rec_tmnr;
		tmnr.tmnr_en = is_tmnr;
		if ((vendor_video_set(rec->rec_enc_list[i + dvr_rec_bitstream_num], VENDOR_VIDEO_TMNR_CTRL, &tmnr)) != HD_OK) goto exit_set_rec_tmnr;
	}
	vendor_video_uninit(rec->rec_enc_list[0]);
exit_set_rec_tmnr: return ret;
}

HD_RESULT lv_start(VIDEO_LIVEVIEW *lv) {
	int i; UINT32 ret = HD_OK;
	if (lv->is_liveview == 0) {
		for (i = 0; i < dvr_lv_bitstream_num; i++) {
			if ((ret = hd_videocap_bind(HD_VIDEOCAP_OUT(i, 0), HD_VIDEOPROC_IN(i, 0))) != HD_OK) return ret;
			if ((ret = hd_videoproc_bind(HD_VIDEOPROC_OUT(i, 0), HD_VIDEOOUT_IN(0, i))) != HD_OK) return ret;
		}
		if ((ret = hd_videocap_start_list(lv->lv_cap_list, dvr_lv_bitstream_num)) != HD_OK) { ret = HD_ERR_NG; goto exit_lv_start; }
		if ((ret = hd_videoproc_start_list(lv->lv_vpe_list, dvr_lv_bitstream_num)) != HD_OK) { ret = HD_ERR_NG; goto exit_lv_start; }
		if ((ret = hd_videoout_start_list(lv->lv_lcd_list, dvr_lv_bitstream_num)) != HD_OK) { ret = HD_ERR_NG; goto exit_lv_start; }
	} else { 
		if ((ret = hd_videoout_start_list(lv->lv_lcd_list, dvr_lv_bitstream_num)) != HD_OK) { ret = HD_ERR_NG; goto exit_lv_start; }
	}
	lv->is_liveview = 1;
exit_lv_start: return ret;
}

HD_RESULT lv_stop(VIDEO_LIVEVIEW *lv) {
	int i; HD_RESULT ret = HD_OK;
	if (lv->is_liveview == 0) return ret;
	lv->is_liveview = 0;
	if ((ret = hd_videocap_stop_list(lv->lv_cap_list, dvr_lv_bitstream_num)) != HD_OK) { ret = HD_ERR_NG; goto exit_lv_stop; }
	if ((ret = hd_videoproc_stop_list(lv->lv_vpe_list, dvr_lv_bitstream_num)) != HD_OK) { ret = HD_ERR_NG; goto exit_lv_stop; }
	if ((ret = hd_videoout_stop_list(lv->lv_lcd_list, dvr_lv_bitstream_num)) != HD_OK) { ret = HD_ERR_NG; goto exit_lv_stop; }
	for (i = 0; i < dvr_lv_bitstream_num; i++) {
		if ((ret = hd_videocap_unbind(HD_VIDEOCAP_OUT(i, 0))) != HD_OK) { ret = HD_ERR_NG; break; }
		if ((ret = hd_videoproc_unbind(HD_VIDEOPROC_OUT(i, 0))) != HD_OK) { ret = HD_ERR_NG; break; }
	}
exit_lv_stop: return ret;
}

HD_RESULT rec_start(VIDEO_RECORD *rec) {
	int i; HD_RESULT ret = HD_OK;
	for (i = 0; i < dvr_rec_bitstream_num; i++) {
		if ((ret = hd_videocap_bind(HD_VIDEOCAP_OUT(i, 1), HD_VIDEOENC_IN(0, i))) != HD_OK) return ret;
		if ((ret = hd_videocap_bind(HD_VIDEOCAP_OUT(i, 2), HD_VIDEOENC_IN(0, i + dvr_rec_bitstream_num))) != HD_OK) return ret;
		if ((ret = hd_videoenc_start(rec->rec_stamp_list[i])) != HD_OK) return ret;
		if ((ret = hd_videoenc_start(rec->rec_stamp_list[i + dvr_rec_bitstream_num])) != HD_OK) return ret;
	}
	if ((ret = hd_videocap_start_list(rec->rec_cap_list, dvr_rec_bitstream_num * 2)) != HD_OK) { ret = HD_ERR_NG; goto exit_rec_start; }
	if ((ret = hd_videoenc_start_list(rec->rec_enc_list, dvr_rec_bitstream_num * 2)) != HD_OK) { ret = HD_ERR_NG; goto exit_rec_start; }
	if (pthread_create(&rec->record_thread_id, NULL, record_thread, (void *)rec) < 0) { ret = HD_ERR_NG; goto exit_rec_start; }
	pthread_setname_np(rec->record_thread_id,"rec");
	rec->is_record = 1;
exit_rec_start: return ret;
}

HD_RESULT rec_stop(VIDEO_RECORD *rec) {
	int i; HD_RESULT ret = HD_OK;
	if (rec->is_record == 0) return HD_OK;
	rec->is_record = 0;
	pthread_join(rec->record_thread_id, NULL);
	if ((ret = hd_videocap_stop_list(rec->rec_cap_list, dvr_rec_bitstream_num * 2)) != HD_OK) { ret = HD_ERR_NG; goto exit_rec_stop; }
	if ((ret = hd_videoenc_stop_list(rec->rec_enc_list, dvr_rec_bitstream_num * 2)) != HD_OK) { ret = HD_ERR_NG; goto exit_rec_stop; }
	for (i = 0; i < dvr_rec_bitstream_num; i++) {
		if ((ret = hd_videoenc_stop(rec->rec_stamp_list[i])) != HD_OK) { ret = HD_ERR_NG; break; }
		if ((ret = hd_videoenc_stop(rec->rec_stamp_list[i + dvr_rec_bitstream_num])) != HD_OK) { ret = HD_ERR_NG; break; }		
		if ((ret = hd_videocap_unbind(HD_VIDEOCAP_OUT(i, 1))) != HD_OK) { ret = HD_ERR_NG; break; }
		if ((ret = hd_videocap_unbind(HD_VIDEOCAP_OUT(i, 2))) != HD_OK) { ret = HD_ERR_NG; break; }
	}
exit_rec_stop: return ret;
}

HD_RESULT pb_start(VIDEO_PLAYBACK *pb) {
	int i; UINT32 ret = HD_OK;
	if (pb->is_playback == 0) {
		for (i = 0; i < dvr_pb_bitstream_num; i++) {
			if ((ret = hd_videodec_bind(HD_VIDEODEC_OUT(0, i), HD_VIDEOPROC_IN(i + dvr_lv_bitstream_num, 0))) != HD_OK) return ret;
			if ((ret = hd_videoproc_bind(HD_VIDEOPROC_OUT(i + dvr_lv_bitstream_num, 0), HD_VIDEOOUT_IN(0, i + dvr_lv_bitstream_num))) != HD_OK) return ret;
		}
		if ((ret = hd_videodec_start_list(pb->pb_dec_list, dvr_pb_bitstream_num)) != HD_OK) { ret = HD_ERR_NG; goto exit_pb_start; }
		if ((ret = hd_videoproc_start_list(pb->pb_vpe_list, dvr_pb_bitstream_num)) != HD_OK) { ret = HD_ERR_NG; goto exit_pb_start; }
		if ((ret = hd_videoout_start_list(pb->pb_lcd_list, dvr_pb_bitstream_num)) != HD_OK) { ret = HD_ERR_NG; goto exit_pb_start; }
	} else { 
		if ((ret = hd_videoout_start_list(pb->pb_lcd_list, dvr_pb_bitstream_num)) != HD_OK) { ret = HD_ERR_NG; goto exit_pb_start; }
	}
	if (pb->is_playback == 0) {
		pb->is_playback = 1;
		if (pthread_create(&pb->playback_thread_id, NULL, playback_thread, (void *)pb) < 0) { ret = HD_ERR_NG; goto exit_pb_start; }
		pthread_setname_np(pb->playback_thread_id,"pb");
	}
exit_pb_start: return ret;
}

HD_RESULT pb_stop(VIDEO_PLAYBACK *pb) {
	int i; HD_RESULT ret = HD_OK;
	if (pb->is_playback == 0) return 0;
	pb->is_playback = 0;
	pthread_join(pb->playback_thread_id, NULL);
	if ((ret = hd_videodec_stop_list(pb->pb_dec_list, dvr_pb_bitstream_num)) != HD_OK) { ret = HD_ERR_NG; goto exit_pb_stop; }
	if ((ret = hd_videoproc_stop_list(pb->pb_vpe_list, dvr_pb_bitstream_num)) != HD_OK) { ret = HD_ERR_NG; goto exit_pb_stop; }
	if ((ret = hd_videoout_stop_list(pb->pb_lcd_list, dvr_pb_bitstream_num)) != HD_OK) { ret = HD_ERR_NG; goto exit_pb_stop; }
	for (i = 0; i < dvr_pb_bitstream_num; i++) {
		if ((ret = hd_videodec_unbind(HD_VIDEODEC_OUT(0, i))) != HD_OK) break;
		if ((ret = hd_videoproc_unbind(HD_VIDEOPROC_OUT(i + dvr_lv_bitstream_num, 0))) != HD_OK) break;
	}
exit_pb_stop: pthread_join(pb->playback_thread_id, NULL); return ret;
}

static HD_RESULT init_stamp_buffer(STAMP_INFO *p_stamp) {
	INT32 size; void *p_va; HD_RESULT ret = HD_OK; FILE *stamp_fd;
	size = p_stamp->dim.w * p_stamp->dim.h * 2;
	if (size < 0) return HD_ERR_NG;
	p_stamp->blk = hd_common_mem_get_block(HD_COMMON_MEM_COMMON_POOL, size, DDR_ID0);
	if (HD_COMMON_MEM_VB_INVALID_BLK == p_stamp->blk) return HD_ERR_NG;
	p_stamp->pa = hd_common_mem_blk2pa(p_stamp->blk);
	if (0 == p_stamp->pa) { hd_common_mem_release_block(p_stamp->blk); return HD_ERR_NG; }
	p_va = hd_common_mem_mmap(HD_COMMON_MEM_MEM_TYPE_NONCACHE, p_stamp->pa, size);
	if (NULL == p_va) return HD_ERR_NG;
	memset(p_va, 0, size);
	if ((stamp_fd = fopen(p_stamp->name, "rb+")) == NULL) goto exit_init_buf;
	fread(p_va, 1, size, stamp_fd);
	fclose(stamp_fd);
exit_init_buf:
	if (HD_OK != hd_common_mem_munmap(p_va, size)) ret = HD_ERR_NG;
	return ret;
}

HD_RESULT uninit_stamp_buffer(STAMP_INFO *p_stamp) {
	if (HD_COMMON_MEM_VB_INVALID_BLK != p_stamp->blk) {
		hd_common_mem_release_block(p_stamp->blk);
		p_stamp->blk = HD_COMMON_MEM_VB_INVALID_BLK;
	}
	p_stamp->blk = HD_COMMON_MEM_VB_INVALID_BLK;
	return HD_OK;
}

HD_RESULT init_module(void) {
	UINT32 ret = HD_OK;
	if ((ret = hd_common_init(1)) != HD_OK) { ret = HD_ERR_NG; goto init_return; }
	if ((ret = hd_videocap_init()) != HD_OK) { ret = HD_ERR_NG; goto init_return; }
	if ((ret = hd_videoproc_init()) != HD_OK) { ret = HD_ERR_NG; goto init_return; }
	if ((ret = hd_videoout_init()) != HD_OK) { ret = HD_ERR_NG; goto init_return; }
	if ((ret = hd_videoenc_init()) != HD_OK) { ret = HD_ERR_NG; goto init_return; }
	if ((ret = hd_videodec_init()) != HD_OK) { ret = HD_ERR_NG; goto init_return; }
init_return: return ret;
}

HD_RESULT open_module(VIDEO_LIVEVIEW *lv, VIDEO_RECORD *rec, VIDEO_PLAYBACK *pb) {
	int i; UINT32 ret = HD_OK;
	for (i = 0; i < dvr_lv_bitstream_num; i++) {
		if ((ret = hd_videocap_open(HD_VIDEOCAP_IN(i, 0), HD_VIDEOCAP_OUT(i, 0), &lv->lv_cap_list[i])) != HD_OK) goto exit_open_module;
		if ((ret = hd_videoproc_open(HD_VIDEOPROC_IN(i, 0), HD_VIDEOPROC_OUT(i, 0), &lv->lv_vpe_list[i])) != HD_OK) goto exit_open_module;
	    if ((ret = hd_videoout_open(HD_VIDEOOUT_IN(0, i), HD_VIDEOOUT_OUT(0, 0), &lv->lv_lcd_list[i])) != HD_OK) goto exit_open_module;
	}
	for (i = 0; i < dvr_pb_bitstream_num; i++) {
		if ((ret = hd_videodec_open(HD_VIDEODEC_IN(0, i), HD_VIDEODEC_OUT(0, i), &pb->pb_dec_list[i])) != HD_OK) goto exit_open_module;
		if ((ret = hd_videoproc_open(HD_VIDEOPROC_IN(i + dvr_lv_bitstream_num, 0), HD_VIDEOPROC_OUT(i + dvr_lv_bitstream_num, 0), &pb->pb_vpe_list[i])) != HD_OK) goto exit_open_module;
	    if ((ret = hd_videoout_open(HD_VIDEOOUT_IN(0, i + dvr_lv_bitstream_num), HD_VIDEOOUT_OUT(0, 0), &pb->pb_lcd_list[i])) != HD_OK) goto exit_open_module;
	}
	for (i = 0; i < dvr_rec_bitstream_num; i++) {
		if ((ret = hd_videocap_open(HD_VIDEOCAP_IN(i, 0), HD_VIDEOCAP_OUT(i, 1), &rec->rec_cap_list[i])) != HD_OK) goto exit_open_module;
		if ((ret = hd_videoenc_open(HD_VIDEOENC_IN(0, i), HD_VIDEOENC_OUT(0, i), &rec->rec_enc_list[i])) != HD_OK) goto exit_open_module;
		if ((ret = hd_videoenc_open(HD_VIDEOENC_IN(0, HD_STAMP(0)), HD_VIDEOENC_OUT(0, i), &rec->rec_stamp_list[i])) != HD_OK) return ret;
		if ((ret = hd_videocap_open(HD_VIDEOCAP_IN(i, 0), HD_VIDEOCAP_OUT(i, 2), &rec->rec_cap_list[i + dvr_rec_bitstream_num])) != HD_OK) goto exit_open_module;
		if ((ret = hd_videoenc_open(HD_VIDEOENC_IN(0, i + dvr_rec_bitstream_num), HD_VIDEOENC_OUT(0, i + dvr_rec_bitstream_num), &rec->rec_enc_list[i + dvr_rec_bitstream_num])) != HD_OK) goto exit_open_module;
		if ((ret = hd_videoenc_open(HD_VIDEOENC_IN(0, HD_STAMP(0)), HD_VIDEOENC_OUT(0, i + dvr_rec_bitstream_num), &rec->rec_stamp_list[i + dvr_rec_bitstream_num])) != HD_OK) return ret;
	}
exit_open_module: return ret;
}

HD_RESULT close_module(VIDEO_LIVEVIEW *lv, VIDEO_RECORD *rec, VIDEO_PLAYBACK *pb) {
	int i; HD_RESULT ret = HD_OK;
	set_rec_tmnr_param(rec, 0);
	set_lv_tmnr_param(lv, 0);
	for (i = 0; i < dvr_lv_bitstream_num; i++) {
		if ((ret = hd_videocap_close(lv->lv_cap_list[i])) != HD_OK) break;
	    if ((ret = hd_videoproc_close(lv->lv_vpe_list[i])) != HD_OK) break;
	    if ((ret = hd_videoout_close(lv->lv_lcd_list[i])) != HD_OK) break;
	}
	for (i = 0; i < dvr_pb_bitstream_num; i++) {
		if ((ret = hd_videodec_close(pb->pb_dec_list[i])) != HD_OK) break;
	    if ((ret = hd_videoproc_close(pb->pb_vpe_list[i])) != HD_OK) break;
	    if ((ret = hd_videoout_close(pb->pb_lcd_list[i])) != HD_OK) break;
	}
	for (i = 0; i < dvr_rec_bitstream_num; i++) {
		if ((ret = hd_videocap_close(rec->rec_cap_list[i])) != HD_OK) break;
	    if ((ret = hd_videocap_close(rec->rec_cap_list[i + dvr_rec_bitstream_num])) != HD_OK) break;
		if ((ret = hd_videoenc_close(rec->rec_stamp_list[i])) != HD_OK) break;
		if ((ret = hd_videoenc_close(rec->rec_stamp_list[i + dvr_rec_bitstream_num])) != HD_OK) break;
		if ((ret = hd_videoenc_close(rec->rec_enc_list[i])) != HD_OK) break;
	    if ((ret = hd_videoenc_close(rec->rec_enc_list[i + dvr_rec_bitstream_num])) != HD_OK) break;
	}
	return ret;
}

HD_RESULT exit_module(void) {
	int ret = HD_OK;
	if ((ret = hd_videocap_uninit()) != HD_OK) { ret = HD_ERR_NG; goto exit_return; }
	if ((ret = hd_videoproc_uninit()) != HD_OK) { ret = HD_ERR_NG; goto exit_return; }
	if ((ret = hd_videoout_uninit()) != HD_OK) { ret = HD_ERR_NG; goto exit_return; }
	if ((ret = hd_videoenc_uninit()) != HD_OK) { ret = HD_ERR_NG; goto exit_return; }
	if ((ret = hd_videodec_uninit()) != HD_OK) { ret = HD_ERR_NG; goto exit_return; }
	if ((ret = hd_common_uninit()) != HD_OK) { ret = HD_ERR_NG; goto exit_return; }
exit_return: return ret;
}

unsigned int time_to_ms(struct timeval *a) {
	return (a->tv_sec * 1000) + (a->tv_usec / 1000);
}

static void *playback_thread(void *arg_pb) {
	VIDEO_PLAYBACK *pb = (VIDEO_PLAYBACK *)arg_pb;
	int ret = 0, length = 0, ch = 0; FILE *bs_fd, *len_fd; char *playback_buffer;
	unsigned int frame_period; unsigned int channel_time; HD_VIDEODEC_SEND_LIST video_bs[dvr_pb_bitstream_num];
	unsigned int perf_start_ms = 0, frame_counts = 0, now_time_ms = 0; struct timeval time_start; unsigned int sleep_ms = 0;
	memset(video_bs, 0, sizeof(video_bs));
	frame_period = 1000 / PB_FRAME_RATE;
	if ((bs_fd = fopen(PATTERN_BS_FILE, "rb+")) == NULL) exit(1);
	if ((len_fd = fopen(PATTERN_LEN_FILE, "rb+")) == NULL) exit(1);
	playback_buffer = malloc(MAINSTREAM_LEN);
	gettimeofday(&time_start, NULL); perf_start_ms = time_to_ms(&time_start); channel_time = perf_start_ms + frame_period;

	while (pb->is_playback) {
		if (fscanf(len_fd, "%d\n", &length) == EOF) {
			fseek(bs_fd, 0, SEEK_SET); fseek(len_fd, 0, SEEK_SET); fscanf(len_fd, "%d\n", &length);
		}
		if (length == 0) break;
		fread(playback_buffer, 1, length, bs_fd);
		for (ch = 0; ch < dvr_pb_bitstream_num; ch++) {
			video_bs[ch].path_id = pb->pb_dec_list[ch]; video_bs[ch].user_bs.p_bs_buf = playback_buffer; video_bs[ch].user_bs.bs_buf_size = length;
		}
		gettimeofday(&time_start, NULL); now_time_ms = time_to_ms(&time_start);
		if ((now_time_ms - perf_start_ms) > INTERVAL_TIME_MS) { frame_counts = 0; perf_start_ms = now_time_ms; }
		sleep_ms = 0;
		if (channel_time > now_time_ms) sleep_ms = channel_time - now_time_ms;
		if (sleep_ms) usleep(sleep_ms * 1000);
		while ((pb->is_playback) && ((ret = hd_videodec_send_list(video_bs, dvr_pb_bitstream_num, 500)) < 0)) { usleep(500 * 1000); continue; }
		channel_time += frame_period; frame_counts++;
	}
	fclose(bs_fd); fclose(len_fd); free(playback_buffer); return 0;
}

static void *record_thread(void *arg_rec) {
	VIDEO_RECORD *rec = (VIDEO_RECORD *)arg_rec;
	int i, j, ret, poll_num = dvr_rec_bitstream_num * 2; struct timeval time_start, poll_start;
	unsigned int perf_start_ms = 0, now_time_ms = 0, poll_time_ms = 0, sleep_ms = 0;
	unsigned int min_frame_period = 1000 / 30, total_time_ms = 0, total_main = 0, total_sub = 0;
	unsigned int frame_counts[MAX_REC_BITSTREAM_NUM * 2]; CHAR *bitstream_data[MAX_REC_BITSTREAM_NUM * 2];
	unsigned int bs_len[MAX_REC_BITSTREAM_NUM * 2]; HD_VIDEOENC_POLL_LIST poll_list[MAX_REC_BITSTREAM_NUM * 2];
	HD_VIDEOENC_RECV_LIST recv_list[MAX_REC_BITSTREAM_NUM * 2];

	memset(poll_list, 0, sizeof(poll_list));
	for (i = 0; i < poll_num; i++) {
		bitstream_data[i] = (char *)malloc(MAINSTREAM_LEN);
		if (bitstream_data[i] == 0) return 0;
		memset(bitstream_data[i], 0, MAINSTREAM_LEN);
		poll_list[i].path_id = rec->rec_enc_list[i]; frame_counts[i] = 0;
	}
	gettimeofday(&time_start, NULL); poll_time_ms = perf_start_ms = time_to_ms(&time_start);

	while (rec->is_record) {
		gettimeofday(&poll_start, NULL);
		if (min_frame_period > (time_to_ms(&poll_start) - poll_time_ms)) {
			sleep_ms = min_frame_period - (time_to_ms(&poll_start) - poll_time_ms);
			usleep((sleep_ms * 1000) / 2);
		}
		poll_time_ms = time_to_ms(&poll_start);
		ret = hd_videoenc_poll_list(poll_list, poll_num, 500);
		if (ret == HD_ERR_TIMEDOUT) continue;

		memset(recv_list, 0, sizeof(recv_list));
		for (i = 0; i < poll_num; i++) {
			if (poll_list[i].revent.event != TRUE) continue;
			if (poll_list[i].revent.bs_size > MAINSTREAM_LEN) continue;
			recv_list[i].path_id = poll_list[i].path_id; recv_list[i].user_bs.p_user_buf = bitstream_data[i];
			recv_list[i].user_bs.user_buf_size = MAINSTREAM_LEN;
		}
		if ((ret = hd_videoenc_recv_list(recv_list, poll_num)) < 0) continue;

		for (i = 0; i < poll_num ; i++) {
			unsigned int bs_size = 0;
			if (recv_list[i].retval >= 0) {
				for (j = 0; j < recv_list[i].user_bs.pack_num; j++) bs_size += recv_list[i].user_bs.video_pack[j].size;
				frame_counts[i]++; bs_len[i] += bs_size;
			}
		}
		gettimeofday(&time_start, NULL); now_time_ms = time_to_ms(&time_start); total_time_ms = now_time_ms - perf_start_ms;
		if (total_time_ms > INTERVAL_TIME_MS) {
			for (i = 0; i < poll_num; i++) {
				if (i < dvr_rec_bitstream_num) total_main += frame_counts[i]; else total_sub += frame_counts[i];
				frame_counts[i] = 0; bs_len[i] = 0;
			}
			perf_start_ms = now_time_ms; total_main = total_sub = 0;
		}
	}
	for (i = 0; i < poll_num; i++) free(bitstream_data[i]);
	return 0;
}

void show_menu(void) {
	printf("\n--- DVR System Ready ---\n");
	printf(" (L)Liveview Toggle\n");
	printf(" (P)Playback\n");
	printf(" (R)Record\n");
	printf(" (Q)Exit\n");
	fflush(stdout);
}

int main(int argc, char *argv[]) {
	int i, key, is_exit = 0, pb_div = 0, rec_tmnr = 1, is_h265 = 1;
	
	// STAMP_INFO 초기화
	STAMP_INFO stamps = {
	    .name = "400x100_argb1555.bin",
	    .dim = {400, 100},
	    .blk = -1, 
	    .pa = 0
	};

#ifdef CONFIG_ENCODE_H264
	is_h265 = 0;
#endif

	if (argc == 4) {
		g_lv_tmnr = atoi(argv[1]);
		rec_tmnr = atoi(argv[2]);
		is_h265 = atoi(argv[3]);
	}

	g_lv.is_liveview = 0;
	g_pb.is_playback = 0;
	g_rec.is_record = 0;	
	
	if (init_module() != HD_OK) goto exit_main;
	if (open_module(&g_lv, &g_rec, &g_pb) != HD_OK) goto exit_main;
	if (init_stamp_buffer(&stamps) != HD_OK) goto exit_main;

	set_lv_tmnr_motion_buffer(&g_lv);
	if (get_lv_cap_caps(&g_lv) != HD_OK) goto exit_main;
	if (get_rec_cap_caps(&g_rec) != HD_OK) goto exit_main;
	if (get_lv_lcd_caps(&g_lv) != HD_OK) goto exit_main;
	if (get_pb_lcd_caps(&g_pb) != HD_OK) goto exit_main;
	
	set_rec_tmnr_param(&g_rec, rec_tmnr);
	set_lv_tmnr_param(&g_lv, g_lv_tmnr);
	
	for (i = 0; i < dvr_rec_bitstream_num; i++) {
		g_rec.enc_width[i] = MAINSTREAM_WIDTH;
		g_rec.enc_height[i] = MAINSTREAM_HEIGHT;
		g_rec.enc_width[i + dvr_rec_bitstream_num] = SUBSTREAM_WIDTH;
		g_rec.enc_height[i + dvr_rec_bitstream_num] = SUBSTREAM_HEIGHT;
	}

	show_menu();

	g_focused_ch = -1; 
	apply_liveview_layout();

	static int is_mouse_started = 0;
	if (is_mouse_started == 0) {
		pthread_t mouse_tid;
		pthread_create(&mouse_tid, NULL, mouse_input_thread, NULL);
		is_mouse_started = 1;
	}

	while (is_exit == 0) {
		key = getchar();
		switch (key) {
		case 'L': case 'l':
			handle_mouse_click(mouse_x, mouse_y);
			break;
		case 'P': case 'p':
			if (pb_div > 1) pb_div--;
			else {
				if (dvr_pb_bitstream_num == 1 || dvr_pb_bitstream_num == 2) pb_div = 2;
				else if (dvr_pb_bitstream_num == 4) pb_div = 2;
				else pb_div = 3;
			}
			printf("Start %sPlayback (div%d)...\n", (is_h265 == 1)? "H265 " : "", pb_div * pb_div);
			lv_stop(&g_lv);
			set_pb_vpe_param(&g_pb, pb_div);
			set_dec_param(&g_pb, pb_div, is_h265);
			set_pb_lcd_param(&g_pb, pb_div);
			pb_start(&g_pb);
			break;
		case 'R': case 'r':
			if (g_rec.is_record == 0) {
				printf("Start Record...\n");
				set_rec_cap_param(&g_rec);
				set_enc_param(&g_rec, &stamps);
				rec_start(&g_rec);
			}
			break;
		case 'd': case 'D':
			hd_debug_run_menu();
			break;
		case 'Q': case 'q':
			rec_stop(&g_rec);
			lv_stop(&g_lv);
			pb_stop(&g_pb);
			is_exit = 1;
			break;
		default:
			show_menu();
			break;
		}
	}

	lv_stop(&g_lv);
	pb_stop(&g_pb);
	rec_stop(&g_rec);

	if (uninit_stamp_buffer(&stamps) != HD_OK) goto exit_main;
	if (close_module(&g_lv, &g_rec, &g_pb) != HD_OK) goto exit_main;
	if (exit_module() != HD_OK) goto exit_main;
exit_main:
	return 0;
}
