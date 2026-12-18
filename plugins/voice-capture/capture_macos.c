#include "capture.h"

#include <dlfcn.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

typedef int32_t OSStatus;
typedef void *AudioQueueRef;
typedef const void *CFStringRef;
typedef void *CFRunLoopRef;

typedef struct {
    double mSampleRate;
    uint32_t mFormatID, mFormatFlags, mBytesPerPacket, mFramesPerPacket;
    uint32_t mBytesPerFrame, mChannelsPerFrame, mBitsPerChannel, mReserved;
} AudioStreamBasicDescription;

typedef struct {
    const uint32_t mAudioDataBytesCapacity;
    void *const mAudioData;
    uint32_t mAudioDataByteSize;
    void *mUserData;
    const uint32_t mPacketDescriptionCapacity;
    void *const mPacketDescriptions;
    uint32_t mPacketDescriptionCount;
} AudioQueueBuffer;

typedef void (*InputCallback)(void *, AudioQueueRef, AudioQueueBuffer *, const void *,
                              uint32_t, const void *);

static struct {
    OSStatus (*NewInput)(const AudioStreamBasicDescription *, InputCallback, void *,
                         CFRunLoopRef, CFStringRef, uint32_t, AudioQueueRef *);
    OSStatus (*AllocateBuffer)(AudioQueueRef, uint32_t, AudioQueueBuffer **);
    OSStatus (*EnqueueBuffer)(AudioQueueRef, AudioQueueBuffer *, uint32_t, const void *);
    OSStatus (*Start)(AudioQueueRef, const void *);
    OSStatus (*Stop)(AudioQueueRef, unsigned char);
    OSStatus (*Dispose)(AudioQueueRef, unsigned char);
    CFRunLoopRef (*GetCurrent)(void);
    int32_t (*RunInMode)(CFStringRef, double, unsigned char);
    CFStringRef *DefaultMode;
} aq;

static int load(void) {
    void *at = cosmo_dlopen("/System/Library/Frameworks/AudioToolbox.framework/AudioToolbox", RTLD_NOW);
    void *cf = cosmo_dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", RTLD_NOW);
    if (!at || !cf) return -1;
    void **slots[] = {
        (void **)&aq.NewInput, (void **)&aq.AllocateBuffer, (void **)&aq.EnqueueBuffer,
        (void **)&aq.Start, (void **)&aq.Stop, (void **)&aq.Dispose,
        (void **)&aq.GetCurrent, (void **)&aq.RunInMode, (void **)&aq.DefaultMode,
    };
    const char *names[] = {
        "AudioQueueNewInput", "AudioQueueAllocateBuffer", "AudioQueueEnqueueBuffer",
        "AudioQueueStart", "AudioQueueStop", "AudioQueueDispose",
        "CFRunLoopGetCurrent", "CFRunLoopRunInMode", "kCFRunLoopDefaultMode",
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        *slots[i] = cosmo_dlsym(i < 6 ? at : cf, names[i]);
        if (!*slots[i]) return -1;
    }
    return 0;
}

/* [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio], or 0 (not
 * determined) when libobjc or AVFoundation can't be loaded. */
static long mic_authorization(void) {
    void *objc = cosmo_dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW);
    void *av = cosmo_dlopen("/System/Library/Frameworks/AVFoundation.framework/AVFoundation", RTLD_NOW);
    if (!objc || !av) return 0;
    void *(*get_class)(const char *) = cosmo_dlsym(objc, "objc_getClass");
    void *(*sel_register)(const char *) = cosmo_dlsym(objc, "sel_registerName");
    long (*send)(void *, void *, void *) = cosmo_dlsym(objc, "objc_msgSend");
    void **audio = cosmo_dlsym(av, "AVMediaTypeAudio");
    if (!get_class || !sel_register || !send || !audio || !*audio) return 0;
    void *device = get_class("AVCaptureDevice");
    if (!device) return 0;
    return send(device, sel_register("authorizationStatusForMediaType:"), *audio);
}

/* Runs inside CFRunLoopRunInMode on the recording thread. */
static void on_input(void *ud, AudioQueueRef q, AudioQueueBuffer *b, const void *ts,
                     uint32_t npkt, const void *descs) {
    (void)ts; (void)npkt; (void)descs;
    Clip *clip = ud;
    if (clip->vad.status != VAD_CONTINUE) return;
    if (clip_feed(clip, b->mAudioData, b->mAudioDataByteSize / 2) == VAD_CONTINUE)
        aq.EnqueueBuffer(q, b, 0, NULL);
}

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

CaptureStatus capture_macos_record(Clip *clip, char *err, size_t err_len) {
    long auth = mic_authorization();
    if (capture_mic_status(auth) == CAPTURE_DENIED) return CAPTURE_DENIED;
    if (load() != 0) return CAPTURE_UNSUPPORTED;

    /* 16 kHz mono s16: 'lpcm', signed integer | packed. */
    AudioStreamBasicDescription fmt = { 16000, 0x6C70636D, 0xC, 2, 1, 2, 1, 16, 0 };
    CFStringRef mode = *aq.DefaultMode;
    AudioQueueRef q = NULL;
    OSStatus st = aq.NewInput(&fmt, on_input, clip, aq.GetCurrent(), mode, 0, &q);
    if (st != 0) {
        snprintf(err, err_len, "AudioQueueNewInput failed (%d)", (int)st);
        return CAPTURE_ERROR;
    }
    CaptureStatus s = CAPTURE_SILENT;
    for (int i = 0; i < 3; i++) {
        AudioQueueBuffer *b = NULL;
        st = aq.AllocateBuffer(q, 640, &b);
        if (st == 0) st = aq.EnqueueBuffer(q, b, 0, NULL);
        if (st != 0) break;
    }
    if (st == 0) st = aq.Start(q, NULL);
    if (st != 0) {
        snprintf(err, err_len, "AudioQueue setup failed (%d)", (int)st);
        s = CAPTURE_ERROR;
    } else {
        long start = now_ms();
        long deadline = start + clip->deadline_ms;
        while (clip->vad.status == VAD_CONTINUE && now_ms() < deadline && !clip_orphaned(clip) &&
               !clip_no_speech_expired(clip, now_ms() - start))
            aq.RunInMode(mode, 0.05, 0);
        if (clip_orphaned(clip)) s = CAPTURE_ERROR;
        else if (clip->vad.status == VAD_DONE) s = CAPTURE_OK;
        else if (clip->vad.status == VAD_CONTINUE) s = clip_deadline_status(clip);
    }
    if (s == CAPTURE_SILENT && voice_mic_prompt_pending(auth, &clip->vad)) s = CAPTURE_PROMPT_PENDING;
    aq.Stop(q, 1);
    aq.Dispose(q, 1);
    return s;
}
