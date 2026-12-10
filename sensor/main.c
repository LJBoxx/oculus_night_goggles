// i should learn cmake too x) but its fine. $ gcc main.c uvc.c esp770u.c ar0134.c -I/c/msys64/ucrt64/include/libusb-1.0 -I/c/msys64/ucrt64/include/SDL2 -L/c/msys64/ucrt64/lib -lmingw32 -lSDL2main -lSDL2 -lusb-1.0 -o goggles
#include <stdio.h>
#include <libusb.h>
//#include <stdint.h>
#include <string.h>
#include <SDL2/SDL.h>
#include <stdlib.h>
#include <math.h>
#include <limits.h>
#include <libgen.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <fcntl.h>
#include <turbojpeg.h>
#ifdef __APPLE__
#include <SDL2/SDL_syswm.h>
#include <objc/runtime.h>
#include <objc/message.h>
#endif

#include "uvc.h"
#include "esp770u.h"
#include "ar0134.h"

#define VID 0x2833
#define PID 0x0211
#define FRAME_W 1280
#define FRAME_H 960
#define FRAME_SIZE (FRAME_W * FRAME_H)
#define NUM_TRANSFERS 10
#define GAIN_STEP 10
#define EXPOSURE_STEP 10

uint8_t frame_buffer[FRAME_SIZE];
int frame_ready = 0;
libusb_context *ctx = NULL;
libusb_device_handle *dev = NULL;
struct libusb_transfer *transfers[NUM_TRANSFERS];
uint8_t buffer[NUM_TRANSFERS][16384*24];
int claim_0 = -1;
int claim_1 = -1;
int running = 0;
int sensor_id = 0; //default to first sensor
int gain =64;
int exposure = 400;
int borderless = 1;
int display = 0;
int usb2 = 0;
tjhandle jpeg_handle = NULL; // JPEG decoder, used on USB 2 links
char sensor_serial[64] = "unknown";

int stopping = 0;          // set while tearing down, so transfers are not resubmitted
int active_transfers = 0;  // transfers currently queued with libusb

// Close the sensor and reset all USB state, so init() can run again (R key) and a second
// clean() is harmless. Leaves the SDL window alone.
void clean() {
    stopping = 1;
    if (ctx != NULL) {
        for (int i = 0; i < NUM_TRANSFERS; i++)
            if (transfers[i]) libusb_cancel_transfer(transfers[i]);
        // Let the cancelled transfers come back before they are freed (at most ~1 s)
        for (int k = 0; k < 100 && active_transfers > 0; k++) {
            struct timeval tv = {0, 10000};
            libusb_handle_events_timeout_completed(ctx, &tv, NULL);
        }
    }
    for (int i = 0; i < NUM_TRANSFERS; i++) {
        if (transfers[i]) libusb_free_transfer(transfers[i]);
        transfers[i] = NULL;
    }
    active_transfers = 0;
    if (dev != NULL) {
        if (claim_1 == 0) {
            libusb_set_interface_alt_setting(dev, 1, 0);
            libusb_release_interface(dev, 1);
        }
        if (claim_0 == 0) libusb_release_interface(dev, 0);
        libusb_close(dev);
        dev = NULL;
    }
    claim_0 = claim_1 = -1;
    if (ctx != NULL) {
        libusb_exit(ctx);
        ctx = NULL;
    }
    stopping = 0;
}

// ---- Image processing ------------------------------------------------------------------
// Both eyes go through the same steps so they look alike:
//   1. convert to linear light, in 1/16 steps (USB 3 frames are linear 8-bit; USB 2 JPEG
//      frames come gamma-encoded ~2.2 by the sensor's bridge chip)
//   2. subtract the per-pixel dark frame (from calibration), then a black level
//   3. apply a 1/2.2 gamma curve
//   4. replace hot pixels found during calibration with their neighbours
// Uncalibrated, the dark frame is 0 and the black level is the sensor floor (~20/255).
#define BLACK_STEP 2
#define DEFAULT_BLACK 20
#define CALIB_FRAMES 32
int black_level = DEFAULT_BLACK;   // linear 8-bit units
uint16_t lut_to_lin[2][256];       // [0] linear source, [1] JPEG source -> linear * 16
uint8_t lut_out[4096];             // linear * 16 after dark subtraction -> display value
uint16_t dark16[FRAME_SIZE];       // per-pixel dark level, linear * 16
uint8_t is_bad[FRAME_SIZE];        // hot pixels
int *bad_list = NULL;
int bad_count = 0;
int calibrating = 0;               // dark frames still to capture
uint32_t *cal_sum = NULL, *cal_sq = NULL;
char exe_dir[1024] = ".";
char calib_path[1200] = "";

void build_luts() {
    for (int v = 0; v < 256; v++) {
        lut_to_lin[0][v] = v * 16;
        lut_to_lin[1][v] = (uint16_t)(16.0 * 255.0 * pow(v / 255.0, 2.2) + 0.5);
    }
    for (int c = 0; c < 4096; c++) {
        double x = (c / 16.0 - black_level) / (255.0 - black_level);
        if (x < 0) x = 0;
        if (x > 1) x = 1;
        lut_out[c] = (uint8_t)(255.0 * pow(x, 1.0 / 2.2) + 0.5);
    }
}

// Calibration file: magic, black level, dark frame, hot pixel list. One file per sensor serial.
void save_calibration() {
    char dir[1100];
    snprintf(dir, sizeof(dir), "%s/calibration", exe_dir);
    mkdir(dir, 0755);
    FILE *f = fopen(calib_path, "wb");
    if (f == NULL) { printf("Could not save calibration to %s\n", calib_path); return; }
    fwrite("NVGC", 1, 4, f);
    fwrite(&black_level, sizeof(int), 1, f);
    fwrite(dark16, sizeof(uint16_t), FRAME_SIZE, f);
    fwrite(&bad_count, sizeof(int), 1, f);
    fwrite(bad_list, sizeof(int), bad_count, f);
    fclose(f);
    printf("Calibration saved to %s\n", calib_path);
}

void clear_calibration() {
    memset(dark16, 0, sizeof(dark16));
    memset(is_bad, 0, sizeof(is_bad));
    bad_count = 0;
    black_level = DEFAULT_BLACK;
    build_luts();
}

void load_calibration() {
    FILE *f = fopen(calib_path, "rb");
    if (f == NULL) { printf("No calibration for this sensor yet (cover it and press C)\n"); return; }
    char magic[4];
    int ok = fread(magic, 1, 4, f) == 4 && memcmp(magic, "NVGC", 4) == 0
          && fread(&black_level, sizeof(int), 1, f) == 1
          && fread(dark16, sizeof(uint16_t), FRAME_SIZE, f) == FRAME_SIZE
          && fread(&bad_count, sizeof(int), 1, f) == 1 && bad_count >= 0 && bad_count <= FRAME_SIZE;
    if (ok) {
        free(bad_list);
        bad_list = malloc(sizeof(int) * (bad_count + 1));
        ok = fread(bad_list, sizeof(int), bad_count, f) == (size_t)bad_count;
    }
    fclose(f);
    if (!ok) { printf("Calibration file %s is invalid, ignoring it\n", calib_path); clear_calibration(); return; }
    memset(is_bad, 0, sizeof(is_bad));
    for (int i = 0; i < bad_count; i++) if (bad_list[i] >= 0 && bad_list[i] < FRAME_SIZE) is_bad[bad_list[i]] = 1;
    build_luts();
    printf("Loaded calibration: %d hot pixels, black level %d\n", bad_count, black_level);
}

void finish_calibration() {
    static uint32_t hist[4096];
    float *sd = malloc(sizeof(float) * FRAME_SIZE);
    memset(hist, 0, sizeof(hist));
    for (int p = 0; p < FRAME_SIZE; p++) {
        double mean = (double)cal_sum[p] / CALIB_FRAMES;
        double var = (double)cal_sq[p] / CALIB_FRAMES - mean * mean;
        dark16[p] = (uint16_t)(mean + 0.5);
        sd[p] = (float)sqrt(var > 0 ? var : 0);
        hist[dark16[p] < 4096 ? dark16[p] : 4095]++;
    }
    // median dark level
    int med_dark = 0;
    for (uint32_t acc = 0; med_dark < 4096 && (acc += hist[med_dark]) < FRAME_SIZE / 2; med_dark++);
    // median noise
    memset(hist, 0, sizeof(hist));
    for (int p = 0; p < FRAME_SIZE; p++) { int s = (int)(sd[p] * 16); hist[s < 4096 ? s : 4095]++; }
    int med_sd16 = 0;
    for (uint32_t acc = 0; med_sd16 < 4096 && (acc += hist[med_sd16]) < FRAME_SIZE / 2; med_sd16++);
    double med_sd = med_sd16 / 16.0;

    // Hot pixels: clearly brighter than the rest in the dark, or flickering much more than the rest
    free(bad_list);
    bad_list = malloc(sizeof(int) * FRAME_SIZE);
    bad_count = 0;
    memset(is_bad, 0, sizeof(is_bad));
    for (int p = 0; p < FRAME_SIZE; p++) {
        if (dark16[p] > med_dark + 6 * 16 || sd[p] > 4 * med_sd + 16) {
            is_bad[p] = 1;
            bad_list[bad_count++] = p;
        }
    }
    free(sd);
    // Black level just above the remaining noise, so dark stays dark without hiding detail
    black_level = (int)ceil(2.5 * med_sd / 16.0);
    if (black_level < 1) black_level = 1;
    build_luts();
    printf("Calibration done: dark level %.1f, noise %.2f, %d hot pixels, black level %d\n",
           med_dark / 16.0, med_sd / 16.0, bad_count, black_level);
    save_calibration();
}

void process_frame(const uint8_t *src, int jpeg) {
    const uint16_t *to_lin = lut_to_lin[jpeg ? 1 : 0];

    if (calibrating > 0) {
        for (int p = 0; p < FRAME_SIZE; p++) {
            uint32_t l = to_lin[src[p]];
            cal_sum[p] += l;
            cal_sq[p] += l * l;
        }
        if (--calibrating == 0) finish_calibration();
    }

    for (int p = 0; p < FRAME_SIZE; p++) {
        int c = (int)to_lin[src[p]] - dark16[p];
        frame_buffer[p] = lut_out[c < 0 ? 0 : c];
    }

    // Hot pixels take the average of the nearest good pixels on the same row
    for (int i = 0; i < bad_count; i++) {
        int p = bad_list[i], x = p % FRAME_W, sum = 0, n = 0;
        for (int d = 1; d <= 3 && x - d >= 0; d++) if (!is_bad[p - d]) { sum += frame_buffer[p - d]; n++; break; }
        for (int d = 1; d <= 3 && x + d < FRAME_W; d++) if (!is_bad[p + d]) { sum += frame_buffer[p + d]; n++; break; }
        frame_buffer[p] = n ? sum / n : 0;
    }

    // While calibrating, show a progress bar along the top of the image
    if (calibrating > 0) {
        int w = FRAME_W * (CALIB_FRAMES - calibrating) / CALIB_FRAMES;
        for (int y = 0; y < 24; y++) memset(&frame_buffer[y * FRAME_W], 255, w);
    }
    frame_ready = 1;
}

// USB 2: decode one JPEG and show it. A JPEG that is cut short or slightly damaged but still
// decodes with only a warning is shown anyway, so the picture keeps moving.
static void show_jpeg(const uint8_t *jpeg, int len) {
    static uint8_t decoded[FRAME_SIZE];
    static int bad_frames = 0;
    static Uint32 last_report = 0;
    int ok = tj3Decompress8(jpeg_handle, jpeg, len, decoded, FRAME_W, TJPF_GRAY) == 0
          || tj3GetErrorCode(jpeg_handle) == TJERR_WARNING;
    if (ok) process_frame(decoded, 1);
    else bad_frames++;
    if (bad_frames > 0 && SDL_GetTicks() - last_report > 2000) {
        printf("USB 2: %d unusable JPEG frame(s), last %d bytes: %s\n", bad_frames, len, tj3GetErrorStr(jpeg_handle));
        bad_frames = 0;
        last_report = SDL_GetTicks();
    }
}

void transfer_handler(struct libusb_transfer *transfer) {
    // Shutting down, cancelled or unplugged: let this transfer go
    if (stopping || running == 0 || transfer->status == LIBUSB_TRANSFER_CANCELLED ||
        transfer->status == LIBUSB_TRANSFER_NO_DEVICE) {
        active_transfers--;
        return;
    }

    // Frames are assembled in work_buffer and only handed on once complete,
    // so the display never shows a half-written frame.
    static uint8_t work_buffer[FRAME_SIZE * 2];
    static int frame_idx = 0;
    static int last_fid = -1;
    static int in_jpeg = 0, prev_ff = 0;

    for (int i = 0; i < transfer->num_iso_packets; i++) {
        struct libusb_iso_packet_descriptor *desc = &transfer->iso_packet_desc[i];
        if (desc->status != LIBUSB_TRANSFER_COMPLETED) continue;

        uint8_t *data = libusb_get_iso_packet_buffer(transfer, i);
        if (desc->actual_length < 2) continue;

        uint8_t header_len = data[0];
        uint8_t header_info = data[1];
        if (header_len < 2 || header_len > desc->actual_length) continue;
        uint8_t *payload = data + header_len;
        int payload_size = desc->actual_length - header_len;

        if (usb2) {
            // USB 2 sends a stream of JPEGs, but the bridge's end-of-frame flags don't always
            // line up with them (the next JPEG's first bytes can arrive before the flag).
            // So ignore the flags and cut images out of the byte stream by their own
            // start (FF D8) and end (FF D9) markers.
            for (int k = 0; k < payload_size; k++) {
                uint8_t b = payload[k];
                if (prev_ff && b == 0xD8) { // start of a new JPEG
                    if (in_jpeg && frame_idx > 1024) show_jpeg(work_buffer, frame_idx - 1); // previous one never ended
                    work_buffer[0] = 0xFF;
                    work_buffer[1] = 0xD8;
                    frame_idx = 2;
                    in_jpeg = 1;
                    prev_ff = 0;
                    continue;
                }
                if (in_jpeg) {
                    if (frame_idx < (int)sizeof(work_buffer)) work_buffer[frame_idx++] = b;
                    else in_jpeg = 0; // runaway image, wait for the next start marker
                    if (prev_ff && b == 0xD9) { // end of this JPEG
                        show_jpeg(work_buffer, frame_idx);
                        in_jpeg = 0;
                        frame_idx = 0;
                    }
                }
                prev_ff = (b == 0xFF);
            }
            continue;
        }

        // USB 3: raw frames of exactly FRAME_SIZE bytes, delimited by the UVC header flags.
        // The frame-ID bit flips at every new frame; if it flipped while data was pending,
        // the previous frame's end flag was lost, so drop that data instead of merging frames.
        int fid = header_info & 0x01;
        if (last_fid != -1 && fid != last_fid && frame_idx > 0) frame_idx = 0;
        last_fid = fid;

        // The payload belongs to the current frame, including on the end-of-frame packet
        if (payload_size > 0 && (frame_idx + payload_size) <= FRAME_SIZE) {
            memcpy(&work_buffer[frame_idx], payload, payload_size);
            frame_idx += payload_size;
        }
        if (header_info & 0x02) { // end of frame
            if (frame_idx == FRAME_SIZE) process_frame(work_buffer, 0); // only show complete frames
            frame_idx = 0;
        }
    }

    if (libusb_submit_transfer(transfer) < 0) active_transfers--;
}

libusb_device_handle* open_sensor_by_index(libusb_context *ctx, int index) {
    libusb_device **list;
    libusb_device_handle *handle = NULL;
    int found = 0;
    
    ssize_t cnt = libusb_get_device_list(ctx, &list);
    
    for (ssize_t i = 0; i < cnt; i++) {
        struct libusb_device_descriptor desc;
        libusb_get_device_descriptor(list[i], &desc);
        
        if (desc.idVendor == VID && desc.idProduct == PID) {
            if (found == index) {
                libusb_open(list[i], &handle);
                break;
            }
            found++;
        }
    }
    
    libusb_free_device_list(list, 1);
    return handle;
}

int init()
{
    struct uvc_probe_commit_control probe = {0};
    probe.bmHint = 0x0001;
    probe.bFormatIndex = 1;
    probe.bFrameIndex = 4;
    probe.dwFrameInterval= 0x00020EE0;
    probe.dwMaxVideoFrameSize = FRAME_SIZE;
    probe.dwMaxPayloadTransferSize = 0x0C00;
    
    int result = libusb_init(&ctx);
    printf("%d\n", result);
    if (result != 0) {
        clean();
        return 1;
    }
    
    //dev = libusb_open_device_with_vid_pid(ctx, VID, PID); //need to change that for multiple device support
    dev = open_sensor_by_index(ctx, sensor_id);
    if (dev == NULL) {
        clean();
        return 1;
    }

    // Calibration is stored per sensor, by serial number, next to this program
    struct libusb_device_descriptor dev_desc;
    unsigned char serial[64] = "unknown";
    if (libusb_get_device_descriptor(libusb_get_device(dev), &dev_desc) == 0 && dev_desc.iSerialNumber)
        libusb_get_string_descriptor_ascii(dev, dev_desc.iSerialNumber, serial, sizeof(serial));
    snprintf(calib_path, sizeof(calib_path), "%s/calibration/%s.bin", exe_dir, serial);
    snprintf(sensor_serial, sizeof(sensor_serial), "%s", serial);
    printf("Sensor %d serial %s\n", sensor_id, serial);
    load_calibration();

    claim_0 = libusb_claim_interface(dev, 0);
    if (claim_0 != 0){
        clean();
        return 1;
    }

    int init_crtl = esp770u_init_unknown(dev);
    printf("%d\n", init_crtl);
    if (init_crtl < 0) {
        clean();
        return 1;
    }

    esp770u_init_radio(dev);

    Sleep(350);  //needed else it would show one pic and "freeze"

    int init_sensor = ar0134_init(dev);
    printf("%d\n", init_sensor);
    if (init_sensor < 0) {
        clean();
        return 1;
    }

    int set_frame_timings = ar0134_set_timings(dev, true);
    printf("%d\n", set_frame_timings);
    if (set_frame_timings < 0) {
        clean();
        return 1;
    }

    // On a USB 2 (high-speed) link the sensor's bridge offers different stream modes:
    // 1280x960 is frame index 2 and arrives as 10-bit pixels in 2 bytes each, at 8 fps.
    usb2 = (libusb_get_device_speed(libusb_get_device(dev)) == LIBUSB_SPEED_HIGH);
    if (usb2) {
        // Raw video only manages 8 fps over USB 2, so use the bridge's MJPEG format (~55 fps)
        printf("USB 2 link: using 1280x960 MJPEG mode\n");
        probe.bFormatIndex = 2;
        probe.bFrameIndex = 2;
        probe.dwFrameInterval = 185185; // 54 fps, in 100 ns units
        probe.dwMaxVideoFrameSize = FRAME_SIZE * 2;
        if (jpeg_handle == NULL) jpeg_handle = tj3Init(TJINIT_DECOMPRESS);
        if (jpeg_handle == NULL) {
            clean();
            return 1;
        }
    }

    Sleep(200);
    //if (&gain != NULL){}
    int set_ae_control = ar0134_set_ae(dev, true); // can be changed for manual, and other param
    printf("%d\n", set_ae_control);
    if (set_ae_control < 0) {
        clean();
        return 1;
    }

    int set_sync = ar0134_set_sync(dev, false);
    printf("%d\n", set_sync);
    if (set_sync < 0) {
        clean();
        return 1;
    }

    claim_1 = libusb_claim_interface(dev, 1);
    printf("%d\n", claim_1);
    if (claim_1 != 0){
        clean();
        return 1;
    }

    int write = uvc_set_cur(dev, 1, 0, VS_PROBE_CONTROL, &probe, sizeof(probe));
    printf("%d\n", write);
    int read = uvc_get_cur(dev, 1, 0, VS_PROBE_CONTROL, &probe, sizeof(probe));
    printf("%d\n", read);
    int set = uvc_set_cur(dev, 1, 0, VS_COMMIT_CONTROL, &probe, sizeof(probe));
    printf("%d\n", set);

    int start_steaming = libusb_set_interface_alt_setting(dev, 1, usb2 ? 3 : 2);
    printf("%d\n", start_steaming);

    // USB 3: 24 packets of 16 KiB. USB 2: 64 packets of 3 KiB (max per microframe on alt 3).
    int num_packets = usb2 ? 64 : 24;
    int packet_len = usb2 ? 3072 : 16384;
    for (int i = 0; i < NUM_TRANSFERS; i++) {
        transfers[i]= libusb_alloc_transfer(num_packets);
        libusb_fill_iso_transfer(transfers[i], dev, 0x81, buffer[i], num_packets * packet_len, num_packets, transfer_handler, NULL, 5000);
        libusb_set_iso_packet_lengths(transfers[i], packet_len);
        int ret = libusb_submit_transfer(transfers[i]);
        if (ret < 0) {
            clean();
            return 1;
        }
        active_transfers++;
    }

    return 0;
}


// ---- Controls --------------------------------------------------------------------------
// The same actions are used by the keyboard and by the control panel (tools/control_panel.py),
// which talks to this program over a local-only UDP port: 47100 + sensor id.
#define CONTROL_PORT_BASE 47100
int ae = 1;                 // auto exposure on/off
float current_fps = 0;
int control_sock = -1;
char display_name[128] = "";  // display chosen by name ("Rift" by default)

void set_gain(int v) {
    // Global gain register is 8-bit (0x20 = 1x): keep it in range so it can't wrap
    gain = v < 8 ? 8 : v > 255 ? 255 : v;
    printf("gain %d\n", gain);
    if (dev != NULL) ar0134_set_gain(dev, gain);
}

void set_exposure(int v) {
    // Exposure is in sensor lines and must stay below the 997-line frame length
    exposure = v < 1 ? 1 : v > 995 ? 995 : v;
    printf("exposure %d\n", exposure);
    if (dev != NULL) ar0134_set_exposure(dev, exposure);
}

void set_auto_exposure(int on) {
    ae = on ? 1 : 0;
    printf("auto exposure %s\n", ae ? "on" : "off (manual gain/exposure)");
    if (dev == NULL) return;
    if (ae) ar0134_set_ae(dev, true);
    else {
        ar0134_set_ae(dev, false);
        ar0134_set_exposure(dev, exposure);
        ar0134_set_gain(dev, gain);
    }
}

void set_black_level(int v) {
    black_level = v < 0 ? 0 : v > 200 ? 200 : v;
    printf("black level %d\n", black_level);
    build_luts();
}

void start_calibration() {
    if (calibrating) return;
    if (cal_sum == NULL) cal_sum = malloc(sizeof(uint32_t) * FRAME_SIZE);
    if (cal_sq == NULL) cal_sq = malloc(sizeof(uint32_t) * FRAME_SIZE);
    memset(cal_sum, 0, sizeof(uint32_t) * FRAME_SIZE);
    memset(cal_sq, 0, sizeof(uint32_t) * FRAME_SIZE);
    calibrating = CALIB_FRAMES;
    printf("Calibrating: keep the sensor covered...\n");
}

void forget_calibration() {
    clear_calibration();
    remove(calib_path);
    printf("Calibration cleared\n");
}

void restart_sensor() {
    printf("Restarting sensor %d...\n", sensor_id);
    clean();
    Sleep(500);
    if (init() != 0) printf("Restart failed, press R to try again\n");
    else if (!ae) set_auto_exposure(0); // keep manual settings after a restart
}

void open_control_socket() {
    control_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (control_sock < 0) return;
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(CONTROL_PORT_BASE + sensor_id);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); // this computer only
    if (bind(control_sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        printf("Control panel port %d busy, panel disabled for this eye\n", CONTROL_PORT_BASE + sensor_id);
        close(control_sock);
        control_sock = -1;
        return;
    }
    fcntl(control_sock, F_SETFL, O_NONBLOCK);
}

// Commands: status | gain N | exposure N | ae 0/1 | black N | calibrate | uncalibrate | restart
void poll_control_socket() {
    if (control_sock < 0) return;
    char buf[256];
    struct sockaddr_in from;
    socklen_t from_len = sizeof(from);
    ssize_t n;
    while ((n = recvfrom(control_sock, buf, sizeof(buf) - 1, 0, (struct sockaddr *)&from, &from_len)) > 0) {
        buf[n] = 0;
        char cmd[32] = "";
        int value = 0;
        int args = sscanf(buf, "%31s %d", cmd, &value);
        if (args >= 2 && strcmp(cmd, "gain") == 0) set_gain(value);
        else if (args >= 2 && strcmp(cmd, "exposure") == 0) set_exposure(value);
        else if (args >= 2 && strcmp(cmd, "ae") == 0) set_auto_exposure(value);
        else if (args >= 2 && strcmp(cmd, "black") == 0) set_black_level(value);
        else if (strcmp(cmd, "calibrate") == 0) start_calibration();
        else if (strcmp(cmd, "uncalibrate") == 0) forget_calibration();
        else if (strcmp(cmd, "restart") == 0) restart_sensor();
        // every command is answered with the current state
        char reply[512];
        int len = snprintf(reply, sizeof(reply),
            "{\"sensor\":%d,\"serial\":\"%s\",\"usb\":\"%s\",\"connected\":%s,\"fps\":%.1f,"
            "\"gain\":%d,\"exposure\":%d,\"ae\":%s,\"black\":%d,\"calibrated\":%s,"
            "\"hot_pixels\":%d,\"calibrating\":%s}",
            sensor_id, sensor_serial, usb2 ? "2" : "3", dev ? "true" : "false", current_fps,
            gain, exposure, ae ? "true" : "false", black_level, bad_count > 0 ? "true" : "false",
            bad_count, calibrating ? "true" : "false");
        sendto(control_sock, reply, len, 0, (struct sockaddr *)&from, from_len);
        from_len = sizeof(from);
    }
}

// macOS draws a menu bar on every display, over the top of the eye windows. Raising the
// windows above it (screen-saver level) makes the eyes cover the whole headset display.
void raise_above_menu_bar(SDL_Window *win) {
#ifdef __APPLE__
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (!SDL_GetWindowWMInfo(win, &info) || info.subsystem != SDL_SYSWM_COCOA) return;
    id nswindow = (id)info.info.cocoa.window;
    const long NSScreenSaverWindowLevel = 1000;
    ((void (*)(id, SEL, long))objc_msgSend)(nswindow, sel_registerName("setLevel:"), NSScreenSaverWindowLevel);
#else
    (void)win;
#endif
}

int find_display() {
    // A number picks that display; a name picks the first display whose name contains it
    if (display_name[0] == 0) return display;
    for (int i = 0; i < SDL_GetNumVideoDisplays(); i++) {
        const char *name = SDL_GetDisplayName(i);
        if (name != NULL && strcasestr(name, display_name) != NULL) return i;
    }
    printf("No display named \"%s\" found, using display 0\n", display_name);
    return 0;
}

int stream() {
    if (SDL_Init(SDL_INIT_VIDEO) < 0) return 1;
    int border = borderless ? SDL_WINDOW_BORDERLESS : 0;
    display = find_display();
    SDL_Rect displayBounds;
    SDL_GetDisplayBounds(display, &displayBounds);
    printf("Using display %d (%s)\n", display, SDL_GetDisplayName(display));

    // One eye per sensor: sensor 0 fills the left half of the chosen display, sensor 1 the right half.
    // Positions are offset by the display's own origin so the window lands on that display.
    int eye_w = displayBounds.w / 2;
    int eye_x = displayBounds.x + (sensor_id == 1 ? eye_w : 0);
    SDL_Window *win = SDL_CreateWindow(sensor_id == 1 ? "Oculus Cam (right)" : "Oculus Cam (left)",
                                       eye_x, displayBounds.y, eye_w, displayBounds.h, border);

    raise_above_menu_bar(win);
    SDL_SetWindowPosition(win, eye_x, displayBounds.y); // macOS may have pushed it below the menu bar
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
    SDL_RenderSetLogicalSize(ren, FRAME_W, FRAME_H);
    // Use IYUV; for grayscale we only update the Y-plane (first W*H bytes)
    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_IYUV, SDL_TEXTUREACCESS_STREAMING, FRAME_W, FRAME_H);

    const Uint8 *state = SDL_GetKeyboardState(NULL);
    open_control_socket();

    running = 1;
    int pressed[SDL_NUM_SCANCODES] = {0};
    Uint32 start_time = SDL_GetTicks();
    Uint32 last_frame_time = start_time, fps_time = start_time;
    int stall_reported = 0, fps_frames = 0;
    SDL_Event ev;
    while (running) {
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) running = 0;
        }
        poll_control_socket();

        // Keys (only for the eye window that has focus), each acting once per press.
        // Ignored for the first half second so stale key state at start-up does nothing.
        int shift = state[SDL_SCANCODE_LSHIFT] || state[SDL_SCANCODE_RSHIFT];
        int keys[] = { SDL_SCANCODE_G, SDL_SCANCODE_E, SDL_SCANCODE_B, SDL_SCANCODE_C, SDL_SCANCODE_A, SDL_SCANCODE_R };
        for (int k = 0; k < 6; k++) {
            int sc = keys[k];
            if (!state[sc]) { pressed[sc] = 0; continue; }
            if (pressed[sc] || SDL_GetTicks() - start_time < 500) { pressed[sc] = 1; continue; }
            pressed[sc] = 1;
            switch (sc) {
                case SDL_SCANCODE_G: set_gain(gain + (shift ? GAIN_STEP : -GAIN_STEP)); break;
                case SDL_SCANCODE_E: set_exposure(exposure + (shift ? EXPOSURE_STEP : -EXPOSURE_STEP)); break;
                // B: lower black level (more shadow detail), Shift+B: raise it (darker blacks)
                case SDL_SCANCODE_B: set_black_level(black_level + (shift ? BLACK_STEP : -BLACK_STEP)); break;
                // C: dark-frame calibration (cover the sensor first), Shift+C: forget it
                case SDL_SCANCODE_C: if (shift) forget_calibration(); else start_calibration(); break;
                case SDL_SCANCODE_A: set_auto_exposure(!ae); break;
                case SDL_SCANCODE_R: restart_sensor(); break;
            }
        }

        if (ctx != NULL) {
            struct timeval tv = {0, 10000}; // 10ms
            libusb_handle_events_timeout_completed(ctx, &tv, NULL);
        } else {
            SDL_Delay(10); // sensor not connected (failed restart)
        }

        if (frame_ready) {
            void* pixels;
            int pitch;
            SDL_LockTexture(tex, NULL, &pixels, &pitch);
            memcpy(pixels, frame_buffer, FRAME_SIZE);
            memset((uint8_t*)pixels + FRAME_SIZE, 128, FRAME_SIZE / 2);
            SDL_UnlockTexture(tex);
            SDL_RenderClear(ren);
            SDL_RenderCopy(ren, tex, NULL, NULL);
            SDL_RenderPresent(ren);
            frame_ready = 0;
            fps_frames++;
            last_frame_time = SDL_GetTicks();
            stall_reported = 0;
        } else if (!stall_reported && SDL_GetTicks() - last_frame_time > 2000) {
            printf("Sensor %d: no new frames for 2 s\n", sensor_id);
            stall_reported = 1;
        }
        if (SDL_GetTicks() - fps_time >= 1000) {
            current_fps = fps_frames * 1000.0f / (SDL_GetTicks() - fps_time);
            fps_frames = 0;
            fps_time = SDL_GetTicks();
        }
    }
    if (control_sock >= 0) close(control_sock);
    return 0;
}

int main(int argc, char *argv[]) {
    setvbuf(stdout, NULL, _IOLBF, 0); // show messages live even when output goes to a log
    char exe_path[PATH_MAX];
    if (realpath(argv[0], exe_path) != NULL) snprintf(exe_dir, sizeof(exe_dir), "%s", dirname(exe_path));
    if (argc > 1) sensor_id = atoi(argv[1]);
    // Display: a number (SDL display index) or part of its name, e.g. "Rift"
    if (argc > 2) {
        char *end;
        long n = strtol(argv[2], &end, 10);
        if (*end == 0) display = (int)n;
        else snprintf(display_name, sizeof(display_name), "%s", argv[2]);
    }
    build_luts();
/*    if (argv[2] != NULL) {
        gain = atoi(argv[2]);
    }
    if (argv[3] != NULL) {
        exposure = atoi(argv[3]);
    }*/
    if (init() == 0) stream();
    clean();
    SDL_Quit();
    return 0;
}