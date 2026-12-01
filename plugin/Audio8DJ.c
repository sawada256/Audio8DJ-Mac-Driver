/**
 * @file Audio8DJ.c
 * @brief AudioServerPlugIn for the Native Instruments Audio 8 DJ.
 *
 * Runs inside coreaudiod. Requires no entitlement and no Apple Developer Program
 * membership: an ad-hoc code signature is enough for local use.
 *
 * coreaudiod is permitted to open the device directly, so the plug-in owns the
 * USB stream itself (see usb_engine.c). There is no helper daemon and no shared
 * memory: the device's own isochronous IN stream is the clock CoreAudio slaves to.
 *
 * Object tree: plug-in, one device, one input and one output stream (8 channels
 * float32 each). The device is published only while the hardware is present;
 * a presence thread polls the USB engine every 250 ms. Two custom device
 * properties carry CFDictionaries: 'hnCT' (input controls, settable) and
 * 'hnST' (status, read-only).
 *
 * Locking: gStateMutex guards the refcount and the zero timestamp anchor;
 * gIOMutex guards USB lifecycle, the client list and gRegistryID. When both
 * are taken, gIOMutex comes first. No lock is held across host callbacks;
 * most notifications go through the serial gNotifyQueue.
 */

#include <CoreAudio/AudioServerPlugIn.h>
#include "usb_engine.h"
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <os/log.h>
#include <stdatomic.h>
#include <unistd.h>
#include <dispatch/dispatch.h>
#include <math.h>

#pragma mark - Configuration

#define kDeviceUID          "hnAudio8DJ:0"          ///< kAudioDevicePropertyDeviceUID; hosts persist it
#define kDeviceModelUID     "hnAudio8DJ:Model"      ///< kAudioDevicePropertyModelUID
#define kManufacturerName   "Native Instruments"    ///< manufacturer for plug-in and device
#define kBoxUID             "hnAudio8DJ:Box"        ///< unused: no box is published (empty box list)

// Custom device properties for the menu bar app and a8dj-ctl (CFDictionary).
#define kA8DJPropertyControl    'hnCT'   ///< input controls: known, mode, liftVinyl, liftCdLine, liftPhono, lock, raw; settable
#define kA8DJPropertyStatus     'hnST'   ///< connection, streaming, MIDI, latency configuration and counters; read-only

// The hardware is 8 analogue in / 8 analogue out.
#define kChannelsPerDirection   8
#define kDefaultSampleRate      48000.0

// How many frames the published clock advances between zero timestamps. The
// engine's ring is a separate, larger buffer (RING_FRAMES in usb_engine.c).
#define kZeroTimeStampPeriod    1024

/** Fixed AudioObjectIDs of the plug-in's objects. */
enum {
    kObjectID_PlugIn        = kAudioObjectPlugInObject,  // 1
    kObjectID_Box           = 2,
    kObjectID_Device        = 3,
    kObjectID_Stream_Input  = 4,
    kObjectID_Stream_Output = 5,
};

#pragma mark - State

static pthread_mutex_t gStateMutex = PTHREAD_MUTEX_INITIALIZER;   ///< guards gRefCount and the zero timestamp anchor

static AudioServerPlugInHostRef gHost = NULL;   ///< host interface, set in Initialize
static UInt32   gRefCount           = 0;        ///< IUnknown reference count
static _Atomic UInt32 gIORunningCount     = 0;  ///< clients between StartIO and StopIO
static _Atomic Float64 gSampleRate         = kDefaultSampleRate;   ///< nominal sample rate in Hz
static _Atomic Boolean gStreamInputActive  = true;   ///< kAudioStreamPropertyIsActive of the input stream
static _Atomic Boolean gStreamOutputActive = true;   ///< kAudioStreamPropertyIsActive of the output stream

// USB lifecycle work never holds the property/clock mutex. In particular,
// a DAW can query state while the previous client's USB transfers are draining.
static pthread_mutex_t gIOMutex = PTHREAD_MUTEX_INITIALIZER;
static _Atomic Boolean gDevicePresent = false;   ///< device object is published
static uint64_t gRegistryID; // protected by gIOMutex
static dispatch_queue_t gNotifyQueue;   ///< serial queue for host notifications, so no lock is held across them
/** A CoreAudio client of the device, from AddDeviceClient. */
typedef struct Client {
    UInt32 id;              ///< CoreAudio client ID
    Boolean running;        ///< between StartIO and StopIO
    struct Client *next;    ///< singly linked list
} Client;
static Client *gClients; // protected by gIOMutex

/**
 * Looks up a client. Caller holds gIOMutex.
 *
 * @param id CoreAudio client ID.
 * @return The client, or NULL.
 */
static Client *FindClient(UInt32 id)
{
    for (Client *c = gClients; c; c = c->next)
        if (c->id == id) return c;
    return NULL;
}

/**
 * Tells the host that kAudioDevicePropertyDeviceIsRunning changed.
 * Runs on gNotifyQueue.
 *
 * @param unused Unused.
 */
static void NotifyRunning(void *unused)
{
    (void)unused;
    AudioObjectPropertyAddress address = { kAudioDevicePropertyDeviceIsRunning,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    if (gHost) gHost->PropertiesChanged(gHost, kObjectID_Device, 1, &address);
}

/**
 * Tells the host that kAudioStreamPropertyIsActive changed. Runs on gNotifyQueue.
 *
 * @param context The stream's AudioObjectID, cast to a pointer.
 */
static void NotifyActive(void *context)
{
    AudioObjectPropertyAddress address = { kAudioStreamPropertyIsActive,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    if (gHost) gHost->PropertiesChanged(gHost, (AudioObjectID)(uintptr_t)context, 1, &address);
}

/** Queues NotifyRunning; safe to call with locks held. */
static void RunningChanged(void)
{
    if (gNotifyQueue) dispatch_async_f(gNotifyQueue, NULL, NotifyRunning);
}

/**
 * Tells the host the device appeared or disappeared: device list and owned
 * objects of the plug-in, plus IsAlive on the device when it went away.
 * Called without driver locks held.
 */
static void NotifyPresence(void)
{
    AudioObjectPropertyAddress alive = { kAudioDevicePropertyDeviceIsAlive,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    AudioObjectPropertyAddress lists[] = {
        { kAudioPlugInPropertyDeviceList, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
        { kAudioObjectPropertyOwnedObjects, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain }
    };
    // No driver lock may be held across host callbacks: the host can reenter.
    if (gHost) {
        if (!gDevicePresent) gHost->PropertiesChanged(gHost, kObjectID_Device, 1, &alive);
        gHost->PropertiesChanged(gHost, kObjectID_PlugIn, 2, lists);
    }
}

// Configuration-change action meaning "latency/safety offsets changed".
// Sample rates are the other actions; no supported rate can be 1.
#define kChangeActionTiming 1   ///< inChangeAction for a latency/safety offset change

/**
 * Asks the host to re-read latency and safety offsets. Runs on gNotifyQueue.
 *
 * The latency config changed between sessions. coreaudiod caches the safety
 * offsets: measured, a plain PropertiesChanged left it on the old values
 * while the engine ran with the new ones. A configuration change makes the
 * host re-read the device, which is how it is meant to learn of this.
 *
 * @param unused Unused.
 */
static void RequestTimingChange(void *unused)
{
    (void)unused;
    if (!gHost) return;
    gHost->RequestDeviceConfigurationChange(gHost, kObjectID_Device, kChangeActionTiming, NULL);
    AudioObjectPropertyAddress a[4] = {
        { kAudioDevicePropertyLatency, kAudioObjectPropertyScopeInput, kAudioObjectPropertyElementMain },
        { kAudioDevicePropertyLatency, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain },
        { kAudioDevicePropertySafetyOffset, kAudioObjectPropertyScopeInput, kAudioObjectPropertyElementMain },
        { kAudioDevicePropertySafetyOffset, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain },
    };
    gHost->PropertiesChanged(gHost, kObjectID_Device, 4, a);
}

static pthread_mutex_t gNameMutex = PTHREAD_MUTEX_INITIALIZER;   ///< guards gDeviceName
static char gDeviceName[A8DJ_NAME_MAX] = A8DJ_DEFAULT_NAME;      ///< kAudioObjectPropertyName of the device

/**
 * Tells the host that the device name changed. Runs on gNotifyQueue.
 *
 * @param unused Unused.
 */
static void NotifyName(void *unused)
{
    (void)unused;
    AudioObjectPropertyAddress a = { kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain };
    if (gHost) gHost->PropertiesChanged(gHost, kObjectID_Device, 1, &a);
}

/**
 * Picks up a renamed device from the config file. Only between sessions:
 * hosts key their saved device selection off the name, so it must not change
 * under a running session.
 */
static void RefreshName(void)
{
    char name[A8DJ_NAME_MAX];
    A8DJ_UsbDeviceName(name, sizeof(name));
    pthread_mutex_lock(&gNameMutex);
    int changed = strcmp(name, gDeviceName) != 0;
    if (changed) snprintf(gDeviceName, sizeof(gDeviceName), "%s", name);
    pthread_mutex_unlock(&gNameMutex);
    if (changed) {
        os_log(OS_LOG_DEFAULT, "Audio8DJ: device name is now %{public}s", name);
        if (gNotifyQueue) dispatch_async_f(gNotifyQueue, NULL, NotifyName);
    }
}

/**
 * Copies the device name as a CFString.
 *
 * @return New string the caller releases.
 */
static CFStringRef CopyDeviceName(void)
{
    pthread_mutex_lock(&gNameMutex);
    CFStringRef name = CFStringCreateWithCString(NULL, gDeviceName, kCFStringEncodingUTF8);
    pthread_mutex_unlock(&gNameMutex);
    return name ? name : CFSTR(A8DJ_DEFAULT_NAME);
}

/**
 * Tells the host that the 'hnCT' control property changed. Runs on gNotifyQueue.
 *
 * @param unused Unused.
 */
static void NotifyControl(void *unused)
{
    (void)unused;
    AudioObjectPropertyAddress a = { kA8DJPropertyControl, kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain };
    if (gHost) gHost->PropertiesChanged(gHost, kObjectID_Device, 1, &a);
}

static unsigned gControlGenSeen;   ///< last control generation notified; presence thread only

/**
 * Device link and input controls, while the device is present.
 *
 * Brings the idle link up when no client is running, polls the controls and
 * notifies 'hnCT' when the control generation moved. Caller holds gIOMutex.
 */
static void RefreshControl(void)
{
    if (gIORunningCount == 0) A8DJ_UsbLinkUp();
    A8DJ_UsbControlPoll();
    unsigned gen = A8DJ_UsbControlGeneration();
    if (gen != gControlGenSeen) {
        gControlGenSeen = gen;
        if (gNotifyQueue) dispatch_async_f(gNotifyQueue, NULL, NotifyControl);
    }
}

/**
 * One presence tick: reloads the latency config while idle, polls the device
 * and publishes or withdraws the device object.
 *
 * On removal the link goes down, all clients are marked stopped and the USB
 * session is stopped; a replacement device is published on a later tick, after
 * the old session drained. Takes gIOMutex, drops it around host notifications.
 */
static void RefreshPresence(void)
{
    pthread_mutex_lock(&gIOMutex);
    if (gIORunningCount == 0 && A8DJ_UsbReloadConfig()) {
        os_log(OS_LOG_DEFAULT, "Audio8DJ: latency config reloaded");
        if (gNotifyQueue) dispatch_async_f(gNotifyQueue, NULL, RequestTimingChange);
    }
    uint64_t identity = A8DJ_UsbPollDevice();
    if (gIORunningCount == 0) RefreshName();
    if (identity == gRegistryID) {
        if (identity) RefreshControl();
        pthread_mutex_unlock(&gIOMutex);
        return;
    }
    if (gRegistryID) {
        A8DJ_UsbLinkDown();
        gDevicePresent = false;
        gRegistryID = 0;
        for (Client *c = gClients; c; c = c->next) c->running = false;
        gIORunningCount = 0;
        pthread_mutex_unlock(&gIOMutex);
        NotifyPresence();
        RunningChanged();
        pthread_mutex_lock(&gIOMutex);
        A8DJ_UsbStop();
        // Publish a replacement on the next pass, after the old USB session
        // has drained. This also handles unplug/replug between two polls.
    } else if (identity) {
        gRegistryID = identity;
        gDevicePresent = true;
        pthread_mutex_unlock(&gIOMutex);
        NotifyPresence();
        return;
    }
    pthread_mutex_unlock(&gIOMutex);
}

/**
 * Presence thread body: RefreshPresence every 250 ms, forever. Detached.
 *
 * @param unused Unused.
 * @return Never returns.
 */
static void *PresenceThread(void *unused)
{
    (void)unused;
    pthread_setname_np("Audio8DJ presence");
    for (;;) { RefreshPresence(); usleep(250000); }
    return NULL;
}

// Anchor for the zero timestamp clock.
static _Atomic Float64 gHostTicksPerFrame = 0.0;   ///< mach ticks per frame at gSampleRate
static UInt64   gAnchorHostTime    = 0;             ///< host time of the last published zero timestamp
static UInt64   gTimestampCount    = 0;             ///< zero timestamp periods elapsed at the anchor
static UInt64   gTimestampSeed     = 0;             ///< seed of the anchor; 0 means no timestamp yet

/** Nominal sample rates the device supports, in Hz. */
static const Float64 kSupportedSampleRates[] = { 44100.0, 48000.0, 88200.0, 96000.0 };
#define kNumSupportedSampleRates (sizeof(kSupportedSampleRates) / sizeof(Float64))

#pragma mark - Helpers

/**
 * Fills the one stream format both streams use: 8 channels packed native-endian
 * float32.
 *
 * @param outFormat Format to fill.
 * @param inRate    Sample rate in Hz.
 */
static void FillStreamFormat(AudioStreamBasicDescription *outFormat, Float64 inRate)
{
    outFormat->mSampleRate       = inRate;
    outFormat->mFormatID         = kAudioFormatLinearPCM;
    outFormat->mFormatFlags      = kAudioFormatFlagIsFloat | kAudioFormatFlagsNativeEndian
                                 | kAudioFormatFlagIsPacked;
    outFormat->mBytesPerPacket   = 4 * kChannelsPerDirection;
    outFormat->mFramesPerPacket  = 1;
    outFormat->mBytesPerFrame    = 4 * kChannelsPerDirection;
    outFormat->mChannelsPerFrame = kChannelsPerDirection;
    outFormat->mBitsPerChannel   = 32;
    outFormat->mReserved         = 0;
}

/**
 * @param inRate Sample rate in Hz.
 * @return true if @p inRate is in kSupportedSampleRates.
 */
static Boolean IsSupportedSampleRate(Float64 inRate)
{
    for (UInt32 i = 0; i < kNumSupportedSampleRates; i++)
        if (kSupportedSampleRates[i] == inRate) return true;
    return false;
}

#pragma mark - Prototypes

static HRESULT   Audio8DJ_QueryInterface(void *inDriver, REFIID inUUID, LPVOID *outInterface);
static ULONG     Audio8DJ_AddRef(void *inDriver);
static ULONG     Audio8DJ_Release(void *inDriver);
static OSStatus  Audio8DJ_Initialize(AudioServerPlugInDriverRef inDriver, AudioServerPlugInHostRef inHost);
static OSStatus  Audio8DJ_CreateDevice(AudioServerPlugInDriverRef, CFDictionaryRef, const AudioServerPlugInClientInfo *, AudioObjectID *);
static OSStatus  Audio8DJ_DestroyDevice(AudioServerPlugInDriverRef, AudioObjectID);
static OSStatus  Audio8DJ_AddDeviceClient(AudioServerPlugInDriverRef, AudioObjectID, const AudioServerPlugInClientInfo *);
static OSStatus  Audio8DJ_RemoveDeviceClient(AudioServerPlugInDriverRef, AudioObjectID, const AudioServerPlugInClientInfo *);
static OSStatus  Audio8DJ_PerformDeviceConfigurationChange(AudioServerPlugInDriverRef, AudioObjectID, UInt64, void *);
static OSStatus  Audio8DJ_AbortDeviceConfigurationChange(AudioServerPlugInDriverRef, AudioObjectID, UInt64, void *);
static Boolean   Audio8DJ_HasProperty(AudioServerPlugInDriverRef, AudioObjectID, pid_t, const AudioObjectPropertyAddress *);
static OSStatus  Audio8DJ_IsPropertySettable(AudioServerPlugInDriverRef, AudioObjectID, pid_t, const AudioObjectPropertyAddress *, Boolean *);
static OSStatus  Audio8DJ_GetPropertyDataSize(AudioServerPlugInDriverRef, AudioObjectID, pid_t, const AudioObjectPropertyAddress *, UInt32, const void *, UInt32 *);
static OSStatus  Audio8DJ_GetPropertyData(AudioServerPlugInDriverRef, AudioObjectID, pid_t, const AudioObjectPropertyAddress *, UInt32, const void *, UInt32, UInt32 *, void *);
static OSStatus  Audio8DJ_SetPropertyData(AudioServerPlugInDriverRef, AudioObjectID, pid_t, const AudioObjectPropertyAddress *, UInt32, const void *, UInt32, const void *);
static OSStatus  Audio8DJ_StartIO(AudioServerPlugInDriverRef, AudioObjectID, UInt32);
static OSStatus  Audio8DJ_StopIO(AudioServerPlugInDriverRef, AudioObjectID, UInt32);
static OSStatus  Audio8DJ_GetZeroTimeStamp(AudioServerPlugInDriverRef, AudioObjectID, UInt32, Float64 *, UInt64 *, UInt64 *);
static OSStatus  Audio8DJ_WillDoIOOperation(AudioServerPlugInDriverRef, AudioObjectID, UInt32, UInt32, Boolean *, Boolean *);
static OSStatus  Audio8DJ_BeginIOOperation(AudioServerPlugInDriverRef, AudioObjectID, UInt32, UInt32, UInt32, const AudioServerPlugInIOCycleInfo *);
static OSStatus  Audio8DJ_DoIOOperation(AudioServerPlugInDriverRef, AudioObjectID, AudioObjectID, UInt32, UInt32, UInt32, const AudioServerPlugInIOCycleInfo *, void *, void *);
static OSStatus  Audio8DJ_EndIOOperation(AudioServerPlugInDriverRef, AudioObjectID, UInt32, UInt32, UInt32, const AudioServerPlugInIOCycleInfo *);

/** The driver vtable handed to the host. */
static AudioServerPlugInDriverInterface gInterface = {
    NULL,
    Audio8DJ_QueryInterface,
    Audio8DJ_AddRef,
    Audio8DJ_Release,
    Audio8DJ_Initialize,
    Audio8DJ_CreateDevice,
    Audio8DJ_DestroyDevice,
    Audio8DJ_AddDeviceClient,
    Audio8DJ_RemoveDeviceClient,
    Audio8DJ_PerformDeviceConfigurationChange,
    Audio8DJ_AbortDeviceConfigurationChange,
    Audio8DJ_HasProperty,
    Audio8DJ_IsPropertySettable,
    Audio8DJ_GetPropertyDataSize,
    Audio8DJ_GetPropertyData,
    Audio8DJ_SetPropertyData,
    Audio8DJ_StartIO,
    Audio8DJ_StopIO,
    Audio8DJ_GetZeroTimeStamp,
    Audio8DJ_WillDoIOOperation,
    Audio8DJ_BeginIOOperation,
    Audio8DJ_DoIOOperation,
    Audio8DJ_EndIOOperation,
};

static AudioServerPlugInDriverInterface *gInterfacePtr = &gInterface;
static AudioServerPlugInDriverRef        gDriverRef    = &gInterfacePtr;

#pragma mark - Factory

void *Audio8DJ_Create(CFAllocatorRef inAllocator, CFUUIDRef inRequestedTypeUUID);

/**
 * CFPlugIn factory function named in the bundle's Info.plist.
 *
 * @param inAllocator         Unused.
 * @param inRequestedTypeUUID Requested plug-in type.
 * @return The driver reference for kAudioServerPlugInTypeUUID, NULL otherwise.
 */
void *Audio8DJ_Create(CFAllocatorRef inAllocator, CFUUIDRef inRequestedTypeUUID)
{
    (void)inAllocator;
    if (!inRequestedTypeUUID || !CFEqual(inRequestedTypeUUID, kAudioServerPlugInTypeUUID)) return NULL;
    return gDriverRef;
}

#pragma mark - IUnknown

/**
 * IUnknown QueryInterface: hands out the driver for IUnknown and the driver
 * interface UUID, adding a reference.
 *
 * @param inDriver Driver reference; must be this plug-in's.
 * @param inUUID       Requested interface UUID.
 * @param outInterface Receives the interface, or NULL.
 * @return S_OK, E_NOINTERFACE, or a kAudioHardware error for bad arguments.
 */
static HRESULT Audio8DJ_QueryInterface(void *inDriver, REFIID inUUID, LPVOID *outInterface)
{
    if (inDriver != gDriverRef || outInterface == NULL) return kAudioHardwareBadObjectError;

    *outInterface = NULL;
    CFUUIDRef uuid = CFUUIDCreateFromUUIDBytes(NULL, inUUID);
    if (uuid == NULL) return kAudioHardwareIllegalOperationError;

    HRESULT result = E_NOINTERFACE;
    if (CFEqual(uuid, IUnknownUUID) || CFEqual(uuid, kAudioServerPlugInDriverInterfaceUUID)) {
        pthread_mutex_lock(&gStateMutex);
        gRefCount++;
        pthread_mutex_unlock(&gStateMutex);
        *outInterface = gDriverRef;
        result = S_OK;
    }
    CFRelease(uuid);
    return result;
}

/**
 * IUnknown AddRef.
 *
 * @param inDriver Driver reference; must be this plug-in's.
 * @return New reference count, 0 for a foreign driver reference.
 */
static ULONG Audio8DJ_AddRef(void *inDriver)
{
    if (inDriver != gDriverRef) return 0;
    pthread_mutex_lock(&gStateMutex);
    ULONG r = ++gRefCount;
    pthread_mutex_unlock(&gStateMutex);
    return r;
}

/**
 * IUnknown Release. The driver is static, so reaching 0 frees nothing.
 *
 * @param inDriver Driver reference; must be this plug-in's.
 * @return New reference count, 0 for a foreign driver reference.
 */
static ULONG Audio8DJ_Release(void *inDriver)
{
    if (inDriver != gDriverRef) return 0;
    pthread_mutex_lock(&gStateMutex);
    ULONG r = (gRefCount > 0) ? --gRefCount : 0;
    pthread_mutex_unlock(&gStateMutex);
    return r;
}

#pragma mark - Lifecycle

/**
 * Host entry point after loading: stores the host, prepares the USB engine
 * (firmware upload), creates the notification queue and starts the presence
 * thread.
 *
 * @param inDriver Driver reference; must be this plug-in's.
 * @param inHost   Host interface for notifications and configuration changes.
 * @return kAudioHardwareNoError, or kAudioHardwareUnspecifiedError if the
 *         presence thread could not be created.
 */
static OSStatus Audio8DJ_Initialize(AudioServerPlugInDriverRef inDriver, AudioServerPlugInHostRef inHost)
{
    if (inDriver != gDriverRef) return kAudioHardwareBadObjectError;

    gHost = inHost;

    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    // Host ticks are nanoseconds scaled by the timebase ratio.
    gHostTicksPerFrame = ((Float64)tb.denom / (Float64)tb.numer) * 1.0e9 / gSampleRate;

    // Gets the firmware onto the device now, so the first StartIO does not have
    // to wait seconds for it and get torn down for being unresponsive.
    A8DJ_UsbPrepare();
    gNotifyQueue = dispatch_queue_create("Audio8DJ notifications", DISPATCH_QUEUE_SERIAL);
    pthread_t presenceThread;
    if (pthread_create(&presenceThread, NULL, PresenceThread, NULL) != 0)
        return kAudioHardwareUnspecifiedError;
    pthread_detach(presenceThread);

    os_log(OS_LOG_DEFAULT, "Audio8DJ: initialized (%d in / %d out @ %.0f Hz)",
           kChannelsPerDirection, kChannelsPerDirection, gSampleRate);
    return kAudioHardwareNoError;
}

/**
 * Not supported: device creation is driven by USB presence, not by application
 * requests.
 *
 * @return kAudioHardwareUnsupportedOperationError.
 */
static OSStatus Audio8DJ_CreateDevice(AudioServerPlugInDriverRef inDriver, CFDictionaryRef inDescription,
                                      const AudioServerPlugInClientInfo *inClientInfo, AudioObjectID *outDeviceObjectID)
{
    (void)inDriver; (void)inDescription; (void)inClientInfo; (void)outDeviceObjectID;
    return kAudioHardwareUnsupportedOperationError;
}

/**
 * Not supported; see Audio8DJ_CreateDevice.
 *
 * @return kAudioHardwareUnsupportedOperationError.
 */
static OSStatus Audio8DJ_DestroyDevice(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID)
{
    (void)inDriver; (void)inDeviceObjectID;
    return kAudioHardwareUnsupportedOperationError;
}

/**
 * Registers a client so StartIO/StopIO can track it. Duplicate IDs are ignored.
 *
 * @param inDriver Driver reference; must be this plug-in's.
 * @param inDeviceObjectID Must be the device object.
 * @param inClientInfo     Client to add.
 * @return kAudioHardwareNoError, kAudioHardwareBadObjectError, or
 *         kAudioHardwareUnspecifiedError when out of memory.
 */
static OSStatus Audio8DJ_AddDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID,
                                         const AudioServerPlugInClientInfo *inClientInfo)
{
    if (inDriver != gDriverRef || inDeviceObjectID != kObjectID_Device || !inClientInfo)
        return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&gIOMutex);
    if (!FindClient(inClientInfo->mClientID)) {
        Client *c = calloc(1, sizeof(*c));
        if (!c) { pthread_mutex_unlock(&gIOMutex); return kAudioHardwareUnspecifiedError; }
        c->id = inClientInfo->mClientID;
        c->next = gClients;
        gClients = c;
    }
    pthread_mutex_unlock(&gIOMutex);
    return kAudioHardwareNoError;
}

/**
 * Forgets a client. If it was the last running one, the USB session stops.
 *
 * @param inDriver Driver reference; must be this plug-in's.
 * @param inDeviceObjectID Must be the device object.
 * @param inClientInfo     Client to remove.
 * @return kAudioHardwareNoError or kAudioHardwareBadObjectError.
 */
static OSStatus Audio8DJ_RemoveDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID,
                                            const AudioServerPlugInClientInfo *inClientInfo)
{
    if (inDriver != gDriverRef || inDeviceObjectID != kObjectID_Device || !inClientInfo)
        return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&gIOMutex);
    Client **slot = &gClients;
    while (*slot && (*slot)->id != inClientInfo->mClientID) slot = &(*slot)->next;
    if (*slot) {
        Client *c = *slot;
        *slot = c->next;
        if (c->running && --gIORunningCount == 0) {
            A8DJ_UsbStop();
            RunningChanged();
        }
        free(c);
    }
    pthread_mutex_unlock(&gIOMutex);
    return kAudioHardwareNoError;
}

/**
 * Applies a change requested via RequestDeviceConfigurationChange.
 *
 * kChangeActionTiming needs no work. Any other action is a sample rate in
 * Hz: the clock anchor is reset and a running USB session is restarted at the
 * new rate. Takes gIOMutex, then gStateMutex.
 *
 * @param inDriver Driver reference; must be this plug-in's.
 * @param inDeviceObjectID Must be the device object.
 * @param inChangeAction   kChangeActionTiming or the new sample rate.
 * @param inChangeInfo     Unused.
 * @return kAudioHardwareNoError; kAudioHardwareIllegalOperationError for an
 *         unsupported rate; kAudioHardwareNotRunningError if the restart failed.
 */
static OSStatus Audio8DJ_PerformDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver,
                                                          AudioObjectID inDeviceObjectID,
                                                          UInt64 inChangeAction, void *inChangeInfo)
{
    (void)inChangeInfo;
    if (inDriver != gDriverRef) return kAudioHardwareBadObjectError;
    if (inDeviceObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;

    // Nothing to do here: the values are already current, and the host
    // re-reads them once this returns.
    if (inChangeAction == kChangeActionTiming) return kAudioHardwareNoError;

    // inChangeAction carries the requested sample rate, set by SetPropertyData.
    Float64 newRate = (Float64)inChangeAction;
    if (!IsSupportedSampleRate(newRate)) return kAudioHardwareIllegalOperationError;

    // The host is not obliged to stop IO before a configuration change, and a
    // DAW that keeps the device open would otherwise never get its new rate.
    // Restart the USB session underneath the running clients instead; the new
    // clock seed tells CoreAudio the timeline started over.
    pthread_mutex_lock(&gIOMutex);
    Boolean wasRunning = gIORunningCount > 0;
    if (wasRunning) A8DJ_UsbStop();
    pthread_mutex_lock(&gStateMutex);
    gSampleRate = newRate;
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    gHostTicksPerFrame = ((Float64)tb.denom / (Float64)tb.numer) * 1.0e9 / newRate;
    gTimestampCount = 0;
    gTimestampSeed = 0;
    gAnchorHostTime = mach_absolute_time();
    pthread_mutex_unlock(&gStateMutex);
    OSStatus err = kAudioHardwareNoError;
    if (wasRunning && A8DJ_UsbStart(newRate) != 0) err = kAudioHardwareNotRunningError;
    pthread_mutex_unlock(&gIOMutex);
    return err;
}

/**
 * Nothing was prepared ahead of a change, so there is nothing to undo.
 *
 * @param inDriver Driver reference; must be this plug-in's.
 * @param inDeviceObjectID Must be the device object.
 * @param inChangeAction   Unused.
 * @param inChangeInfo     Unused.
 * @return kAudioHardwareNoError or kAudioHardwareBadObjectError.
 */
static OSStatus Audio8DJ_AbortDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver,
                                                        AudioObjectID inDeviceObjectID,
                                                        UInt64 inChangeAction, void *inChangeInfo)
{
    (void)inChangeAction; (void)inChangeInfo;
    if (inDriver != gDriverRef) return kAudioHardwareBadObjectError;
    if (inDeviceObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;
    return kAudioHardwareNoError;
}

/**
 * Checks object, scope and element of a property address.
 *
 * One address policy shared by Has/Get/Size/Set. Claiming a property at a
 * nonexistent element or scope makes hosts cache a capability we cannot honor.
 * Only the device's channel names live on elements 1 to 8; per-direction
 * device properties need the input or output scope; everything else is
 * global scope, main element.
 *
 * @param object  Object the property is asked on.
 * @param address Property address.
 * @return 0 if valid; kAudioHardwareBadObjectError for an unknown object;
 *         kAudioHardwareUnknownPropertyError otherwise.
 */
static OSStatus ValidatePropertyAddress(AudioObjectID object, const AudioObjectPropertyAddress *address)
{
    if (object != kObjectID_PlugIn && object != kObjectID_Device &&
        object != kObjectID_Stream_Input && object != kObjectID_Stream_Output)
        return kAudioHardwareBadObjectError;
    if (!address) return kAudioHardwareUnknownPropertyError;
    AudioObjectPropertyScope scope = address->mScope;
    // Per-channel names are the one property published on channel elements.
    if (object == kObjectID_Device && address->mSelector == kAudioObjectPropertyElementName)
        return (scope == kAudioObjectPropertyScopeInput || scope == kAudioObjectPropertyScopeOutput) &&
               address->mElement >= 1 && address->mElement <= kChannelsPerDirection
            ? 0 : kAudioHardwareUnknownPropertyError;
    if (address->mElement != kAudioObjectPropertyElementMain)
        return kAudioHardwareUnknownPropertyError;
    if (object == kObjectID_Device) {
        switch (address->mSelector) {
        case kAudioObjectPropertyOwnedObjects:
        case kAudioDevicePropertyStreams:
        case kAudioObjectPropertyControlList:
            return scope == kAudioObjectPropertyScopeGlobal || scope == kAudioObjectPropertyScopeInput ||
                   scope == kAudioObjectPropertyScopeOutput ? 0 : kAudioHardwareUnknownPropertyError;
        case kAudioDevicePropertyLatency:
        case kAudioDevicePropertySafetyOffset:
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
        case kAudioDevicePropertyPreferredChannelsForStereo:
        case kAudioDevicePropertyPreferredChannelLayout:
            return scope == kAudioObjectPropertyScopeInput || scope == kAudioObjectPropertyScopeOutput
                ? 0 : kAudioHardwareUnknownPropertyError;
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
            return scope == kAudioObjectPropertyScopeOutput ? 0 : kAudioHardwareUnknownPropertyError;
        default: break;
        }
    }
    return scope == kAudioObjectPropertyScopeGlobal ? 0 : kAudioHardwareUnknownPropertyError;
}

#pragma mark - Property dispatch

/**
 * A property exists if its address is valid and its size can be resolved.
 *
 * @param inDriver Driver reference; must be this plug-in's.
 * @param inObjectID  Object to ask.
 * @param inClientPID Unused (forwarded).
 * @param inAddress   Property address.
 * @return true if the object has the property.
 */
static Boolean Audio8DJ_HasProperty(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID,
                                    pid_t inClientPID, const AudioObjectPropertyAddress *inAddress)
{
    if (inDriver != gDriverRef || ValidatePropertyAddress(inObjectID, inAddress) != 0) return false;
    if (inObjectID == kObjectID_PlugIn &&
        inAddress->mSelector == kAudioPlugInPropertyTranslateUIDToDevice) return true;
    UInt32 size = 0;
    return Audio8DJ_GetPropertyDataSize(inDriver, inObjectID, inClientPID, inAddress, 0, NULL, &size)
           == kAudioHardwareNoError;
}

/**
 * Settable: the device's nominal sample rate and 'hnCT', and the streams'
 * IsActive, virtual and physical format.
 *
 * @param inDriver Driver reference; must be this plug-in's.
 * @param inObjectID     Object to ask.
 * @param inClientPID    Unused (forwarded).
 * @param inAddress      Property address.
 * @param outIsSettable  Receives the answer.
 * @return kAudioHardwareNoError, kAudioHardwareBadObjectError, or
 *         kAudioHardwareUnknownPropertyError.
 */
static OSStatus Audio8DJ_IsPropertySettable(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID,
                                            pid_t inClientPID, const AudioObjectPropertyAddress *inAddress,
                                            Boolean *outIsSettable)
{
    (void)inClientPID;
    if (inDriver != gDriverRef || inAddress == NULL || outIsSettable == NULL)
        return kAudioHardwareBadObjectError;

    if (inObjectID != kObjectID_PlugIn && inObjectID != kObjectID_Device &&
        inObjectID != kObjectID_Stream_Input && inObjectID != kObjectID_Stream_Output)
        return kAudioHardwareBadObjectError;
    if (!Audio8DJ_HasProperty(inDriver, inObjectID, inClientPID, inAddress))
        return kAudioHardwareUnknownPropertyError;
    *outIsSettable = (inObjectID == kObjectID_Device &&
                     (inAddress->mSelector == kAudioDevicePropertyNominalSampleRate ||
                      inAddress->mSelector == kA8DJPropertyControl)) ||
        ((inObjectID == kObjectID_Stream_Input || inObjectID == kObjectID_Stream_Output) &&
         (inAddress->mSelector == kAudioStreamPropertyIsActive ||
          inAddress->mSelector == kAudioStreamPropertyVirtualFormat ||
          inAddress->mSelector == kAudioStreamPropertyPhysicalFormat));
    return kAudioHardwareNoError;
}

/**
 * Resolves a property's size by fetching it into a 1 KiB scratch buffer,
 * except for TranslateUIDToDevice and the CFDictionary custom properties,
 * whose sizes are fixed.
 *
 * @param inDriver Driver reference; must be this plug-in's.
 * @param inObjectID          Object to ask.
 * @param inClientPID         Unused (forwarded).
 * @param inAddress           Property address.
 * @param inQualifierDataSize Qualifier size (forwarded).
 * @param inQualifierData     Qualifier (forwarded).
 * @param outDataSize         Receives the size in bytes.
 * @return kAudioHardwareNoError or the error GetPropertyData would return.
 */
static OSStatus Audio8DJ_GetPropertyDataSize(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID,
                                             pid_t inClientPID, const AudioObjectPropertyAddress *inAddress,
                                             UInt32 inQualifierDataSize, const void *inQualifierData,
                                             UInt32 *outDataSize)
{
    (void)inClientPID; (void)inQualifierDataSize; (void)inQualifierData;
    if (inDriver != gDriverRef || inAddress == NULL || outDataSize == NULL)
        return kAudioHardwareBadObjectError;

    OSStatus addressError = ValidatePropertyAddress(inObjectID, inAddress);
    if (addressError) return addressError;

    if (inObjectID == kObjectID_PlugIn &&
        inAddress->mSelector == kAudioPlugInPropertyTranslateUIDToDevice) {
        *outDataSize = sizeof(AudioObjectID);
        return kAudioHardwareNoError;
    }
    // Asking for the data would create (and leak) the dictionary.
    if (inObjectID == kObjectID_Device &&
        (inAddress->mSelector == kA8DJPropertyControl || inAddress->mSelector == kA8DJPropertyStatus)) {
        *outDataSize = sizeof(CFPropertyListRef);
        return kAudioHardwareNoError;
    }
    // Resolving the size by asking for the data keeps the two paths from
    // drifting apart; the buffer is large enough for every property here.
    union { max_align_t alignment; UInt8 bytes[1024]; } scratch;
    UInt32 written = 0;
    OSStatus err = Audio8DJ_GetPropertyData(inDriver, inObjectID, inClientPID, inAddress,
                                            inQualifierDataSize, inQualifierData,
                                            sizeof(scratch.bytes), &written, scratch.bytes);
    if (err == kAudioHardwareNoError) *outDataSize = written;
    return err;
}

/**
 * Copies one scalar property value of @p type to outData and returns from the
 * enclosing getter; fails with kAudioHardwareBadPropertySizeError if inDataSize
 * is too small. Expects inDataSize, outData and outDataSize in scope.
 */
#define RETURN_VALUE(expr, type)                                              \
    do {                                                                      \
        if (inDataSize < sizeof(type)) return kAudioHardwareBadPropertySizeError; \
        type propertyValue = (expr);                                        \
        memcpy(outData, &propertyValue, sizeof(type));                                          \
        *outDataSize = sizeof(type);                                          \
        return kAudioHardwareNoError;                                         \
    } while (0)

/**
 * Properties of the plug-in object. The device appears in the device list
 * only while present; there is no box.
 *
 * @param inAddress           Property address.
 * @param inQualifierDataSize Qualifier size (TranslateUIDToDevice only).
 * @param inQualifierData     Qualifier: a CFStringRef UID (TranslateUIDToDevice only).
 * @param inDataSize          Capacity of @p outData.
 * @param outDataSize         Receives the bytes written.
 * @param outData             Destination.
 * @return kAudioHardwareNoError, kAudioHardwareBadPropertySizeError, or
 *         kAudioHardwareUnknownPropertyError.
 */
static OSStatus GetPlugInProperty(const AudioObjectPropertyAddress *inAddress, UInt32 inQualifierDataSize,
                                  const void *inQualifierData, UInt32 inDataSize, UInt32 *outDataSize,
                                  void *outData)
{
    switch (inAddress->mSelector) {
    case kAudioObjectPropertyBaseClass:   RETURN_VALUE(kAudioObjectClassID, AudioClassID);
    case kAudioObjectPropertyClass:       RETURN_VALUE(kAudioPlugInClassID, AudioClassID);
    case kAudioObjectPropertyOwner:       RETURN_VALUE(kAudioObjectUnknown, AudioObjectID);
    case kAudioObjectPropertyManufacturer:
        RETURN_VALUE(CFSTR(kManufacturerName), CFStringRef);

    case kAudioObjectPropertyOwnedObjects:
    case kAudioPlugInPropertyDeviceList: {
        AudioObjectID ids[1] = { kObjectID_Device };
        UInt32 n = (UInt32)(inDataSize / sizeof(AudioObjectID));
        if (n > 1) n = 1;
        if (!gDevicePresent) n = 0;
        memcpy(outData, ids, n * sizeof(AudioObjectID));
        *outDataSize = n * sizeof(AudioObjectID);
        return kAudioHardwareNoError;
    }

    case kAudioPlugInPropertyBoxList: {
        *outDataSize = 0;
        return kAudioHardwareNoError;
    }

    case kAudioPlugInPropertyTranslateUIDToDevice: {
        if (inQualifierDataSize != sizeof(CFStringRef) || !inQualifierData) return kAudioHardwareBadPropertySizeError;
        CFStringRef uid;
        memcpy(&uid, inQualifierData, sizeof(uid));
        CFStringRef mine = CFSTR(kDeviceUID);
        RETURN_VALUE(gDevicePresent && uid && CFEqual(uid, mine) ? kObjectID_Device : kAudioObjectUnknown, AudioObjectID);
    }

    case kAudioPlugInPropertyResourceBundle:
        RETURN_VALUE(CFSTR(""), CFStringRef);

    default:
        return kAudioHardwareUnknownPropertyError;
    }
}

#pragma mark - Custom properties (control, status)

/**
 * Sets a CFNumber value in a dictionary; silently skipped if allocation fails.
 *
 * @param d     Dictionary.
 * @param key   Key.
 * @param value Value.
 */
static void PutNumber(CFMutableDictionaryRef d, CFStringRef key, long long value)
{
    CFNumberRef n = CFNumberCreate(NULL, kCFNumberLongLongType, &value);
    if (n) { CFDictionarySetValue(d, key, n); CFRelease(n); }
}

/**
 * Sets a CFBoolean value in a dictionary.
 *
 * @param d     Dictionary.
 * @param key   Key.
 * @param value Nonzero for true.
 */
static void PutBool(CFMutableDictionaryRef d, CFStringRef key, int value)
{
    CFDictionarySetValue(d, key, value ? kCFBooleanTrue : kCFBooleanFalse);
}

/**
 * @return New empty mutable dictionary with CFType callbacks (caller releases),
 *         or NULL.
 */
static CFMutableDictionaryRef NewDict(void)
{
    return CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                     &kCFTypeDictionaryValueCallBacks);
}

/**
 * Builds the 'hnCT' value: "known", "mode", "liftVinyl", "liftCdLine",
 * "liftPhono", "lock" and "raw" (the six control bytes as CFData). Fields are
 * zero while "known" is false.
 *
 * @return New dictionary (caller releases), or NULL.
 */
static CFDictionaryRef CopyControlDict(void)
{
    CFMutableDictionaryRef d = NewDict();
    if (!d) return NULL;
    A8DJ_Control c = { 0 };
    int known = A8DJ_UsbControlGet(&c) == 0;
    PutBool(d, CFSTR("known"), known);
    PutNumber(d, CFSTR("mode"), c.mode);
    PutBool(d, CFSTR("liftVinyl"), c.liftVinyl);
    PutBool(d, CFSTR("liftCdLine"), c.liftCdLine);
    PutBool(d, CFSTR("liftPhono"), c.liftPhono);
    PutBool(d, CFSTR("lock"), c.lock);
    uint8_t raw[A8DJ_CONTROL_BYTES] = { 0 };
    A8DJ_UsbControlGetRaw(raw);
    CFDataRef data = CFDataCreate(NULL, raw, sizeof(raw));
    if (data) { CFDictionarySetValue(d, CFSTR("raw"), data); CFRelease(data); }
    return d;
}

/**
 * Builds the 'hnST' value: connection, streaming and MIDI state, rate,
 * firmware version, latency configuration, EP1/MIDI counters, control change
 * history, foreign clients and stream health counters (see A8DJ_Stats).
 *
 * @return New dictionary (caller releases), or NULL.
 */
static CFDictionaryRef CopyStatusDict(void)
{
    CFMutableDictionaryRef d = NewDict();
    if (!d) return NULL;
    A8DJ_Stats st;
    A8DJ_UsbGetStats(&st);
    PutBool(d, CFSTR("connected"), gDevicePresent);
    PutBool(d, CFSTR("streaming"), st.streaming);
    PutBool(d, CFSTR("midi"), st.midi);
    PutNumber(d, CFSTR("rate"), (long long)gSampleRate);
    PutNumber(d, CFSTR("firmware"), A8DJ_UsbFirmwareVersion());
    PutNumber(d, CFSTR("uframes"), st.uframes);
    PutNumber(d, CFSTR("nbuf"), st.nbuf);
    PutNumber(d, CFSTR("inNbuf"), st.inNbuf);
    PutNumber(d, CFSTR("linkAlt"), st.linkAlt);
    PutNumber(d, CFSTR("ep1Packets"), st.ep1Packets);
    PutNumber(d, CFSTR("ep1LastCmd"), st.ep1LastCmd);
    PutNumber(d, CFSTR("ep1LastResult"), st.ep1LastResult);
    PutNumber(d, CFSTR("midiIn"), st.midiIn);
    PutNumber(d, CFSTR("midiOut"), st.midiOut);
    PutNumber(d, CFSTR("ctlChanges"), st.ctlChanges);
    char history[1024];
    A8DJ_UsbControlHistory(history, sizeof(history));
    CFStringRef h = CFStringCreateWithCString(NULL, history, kCFStringEncodingUTF8);
    if (h) { CFDictionarySetValue(d, CFSTR("ctlHistory"), h); CFRelease(h); }
    CFStringRef foreign = CFStringCreateWithCString(NULL, st.foreignClients, kCFStringEncodingUTF8);
    if (foreign) { CFDictionarySetValue(d, CFSTR("foreignClients"), foreign); CFRelease(foreign); }
    CFStringRef serial = CFStringCreateWithCString(NULL, st.serial, kCFStringEncodingUTF8);
    if (serial) { CFDictionarySetValue(d, CFSTR("serial"), serial); CFRelease(serial); }
    CFStringRef name = CopyDeviceName();
    CFDictionarySetValue(d, CFSTR("name"), name);
    CFRelease(name);
    PutNumber(d, CFSTR("inMarginUs"), st.inMarginUs);
    PutNumber(d, CFSTR("outMarginUs"), st.outMarginUs);
    PutNumber(d, CFSTR("hwLatencyInUs"), st.hwLatencyInUs);
    PutNumber(d, CFSTR("hwLatencyOutUs"), st.hwLatencyOutUs);
    PutNumber(d, CFSTR("resyncsIn"), st.resyncsIn);
    PutNumber(d, CFSTR("resyncsOut"), st.resyncsOut);
    PutNumber(d, CFSTR("inStarve"), st.inStarve);
    PutNumber(d, CFSTR("outStarve"), st.outStarve);
    PutNumber(d, CFSTR("clockErrMaxUs"), st.clockErrMaxUs);
    PutNumber(d, CFSTR("midiSendFails"), st.midiSendFails);
    PutNumber(d, CFSTR("midiLost"), st.midiLost);
    return d;
}

/**
 * Reads an optional boolean key. Returns false if present with the wrong type.
 *
 * @param d     Dictionary.
 * @param key   Key.
 * @param value Receives the value if present; untouched otherwise.
 * @return true if absent or a CFBoolean.
 */
static bool ReadBool(CFDictionaryRef d, CFStringRef key, bool *value)
{
    CFTypeRef v = CFDictionaryGetValue(d, key);
    if (!v) return true;
    if (CFGetTypeID(v) != CFBooleanGetTypeID()) return false;
    *value = CFBooleanGetValue(v);
    return true;
}

/**
 * Sets 'hnCT' from a CFDictionary.
 *
 * Partial update: missing keys keep their value. "mode" alone also applies
 * the ground-lift preset; explicit lift keys override it. Writes the device
 * under gIOMutex and notifies 'hnCT' on success.
 *
 * @param inDataSize Must be sizeof(CFPropertyListRef).
 * @param inData     Pointer to the CFDictionaryRef.
 * @return kAudioHardwareNoError; kAudioHardwareBadPropertySizeError;
 *         kAudioHardwareIllegalOperationError for a malformed dictionary;
 *         kAudioHardwareNotRunningError if the state is unknown or the write
 *         failed.
 */
static OSStatus SetControlProperty(UInt32 inDataSize, const void *inData)
{
    if (inDataSize != sizeof(CFPropertyListRef)) return kAudioHardwareBadPropertySizeError;
    CFPropertyListRef plist;
    memcpy(&plist, inData, sizeof(plist));
    if (!plist || CFGetTypeID(plist) != CFDictionaryGetTypeID()) return kAudioHardwareIllegalOperationError;
    CFDictionaryRef d = plist;

    // Partial updates build on the device's state; an unknown state would
    // silently clear the lock and the lifts.
    A8DJ_Control c = { 0 };
    if (A8DJ_UsbControlGet(&c) != 0) return kAudioHardwareNotRunningError;
    CFTypeRef mode = CFDictionaryGetValue(d, CFSTR("mode"));
    if (mode) {
        int m = -1;
        if (CFGetTypeID(mode) != CFNumberGetTypeID() || !CFNumberGetValue(mode, kCFNumberIntType, &m) ||
            m < 0 || m > A8DJ_MODE_PHONO)
            return kAudioHardwareIllegalOperationError;
        c = A8DJ_ControlForMode(c, (uint8_t)m);
    }
    if (!ReadBool(d, CFSTR("liftVinyl"), &c.liftVinyl) || !ReadBool(d, CFSTR("liftCdLine"), &c.liftCdLine) ||
        !ReadBool(d, CFSTR("liftPhono"), &c.liftPhono) || !ReadBool(d, CFSTR("lock"), &c.lock))
        return kAudioHardwareIllegalOperationError;

    // Serialized with the presence worker, which also drives the controls.
    pthread_mutex_lock(&gIOMutex);
    int rc = A8DJ_UsbControlSet(c);
    pthread_mutex_unlock(&gIOMutex);
    if (rc != 0) return kAudioHardwareNotRunningError;
    if (gNotifyQueue) dispatch_async_f(gNotifyQueue, NULL, NotifyControl);
    return kAudioHardwareNoError;
}

/**
 * Properties of the device object, including 'hnCT' and 'hnST'.
 *
 * @param inAddress   Property address (already validated).
 * @param inDataSize  Capacity of @p outData.
 * @param outDataSize Receives the bytes written.
 * @param outData     Destination.
 * @return kAudioHardwareNoError, kAudioHardwareBadPropertySizeError,
 *         kAudioHardwareUnspecifiedError (dictionary allocation), or
 *         kAudioHardwareUnknownPropertyError.
 */
static OSStatus GetDeviceProperty(const AudioObjectPropertyAddress *inAddress, UInt32 inDataSize,
                                  UInt32 *outDataSize, void *outData)
{
    switch (inAddress->mSelector) {
    case kAudioObjectPropertyBaseClass:   RETURN_VALUE(kAudioObjectClassID, AudioClassID);
    case kAudioObjectPropertyClass:       RETURN_VALUE(kAudioDeviceClassID, AudioClassID);
    case kAudioObjectPropertyOwner:       RETURN_VALUE(kObjectID_PlugIn, AudioObjectID);

    case kAudioObjectPropertyName:
        // Changes only when the user renames the device (RefreshName), never
        // with live state: hosts key their saved device selection off this
        // string, so folding live status into it made them lose the device and
        // put up a re-selection dialog every time the state changed. Live
        // state goes to /tmp/a8dj-status.txt instead.
        RETURN_VALUE(CopyDeviceName(), CFStringRef);
    case kAudioObjectPropertyManufacturer:
        RETURN_VALUE(CFSTR(kManufacturerName), CFStringRef);
    case kAudioDevicePropertyDeviceUID:
        RETURN_VALUE(CFSTR(kDeviceUID), CFStringRef);
    case kAudioDevicePropertyModelUID:
        RETURN_VALUE(CFSTR(kDeviceModelUID), CFStringRef);

    case kAudioDevicePropertyTransportType:
        RETURN_VALUE(kAudioDeviceTransportTypeUSB, UInt32);
    case kAudioDevicePropertyClockDomain:
        RETURN_VALUE(0, UInt32);
    case kAudioDevicePropertyDeviceIsAlive:
        RETURN_VALUE(gDevicePresent ? 1 : 0, UInt32);
    case kAudioDevicePropertyDeviceIsRunning:
        RETURN_VALUE(gIORunningCount > 0 ? 1 : 0, UInt32);
    case kAudioDevicePropertyDeviceCanBeDefaultDevice:
    case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
        RETURN_VALUE(1, UInt32);
    case kAudioObjectPropertyIdentify:
    case kAudioDevicePropertyIsHidden:
        RETURN_VALUE(0, UInt32);

    case kAudioDevicePropertyLatency:
        // CoreAudio adds Latency and SafetyOffset for the latency apps see.
        // The queue lead lives in the safety offset (it is what makes the HAL
        // write early), so this holds only what lies outside the published
        // timeline. It used to repeat the lead and overstate output latency.
        RETURN_VALUE(A8DJ_UsbDeviceLatencyFrames(gSampleRate,
                         inAddress->mScope == kAudioObjectPropertyScopeInput), UInt32);
    case kAudioDevicePropertySafetyOffset:
        // Measured: kAudioDevicePropertyLatency does not move CoreAudio's write
        // position at all (it is reported to apps, not used for scheduling).
        // How far ahead the HAL writes is set by the safety offset, so for
        // output it has to cover the whole lead the engine reads with, plus the
        // transfer it is filling. Capture only needs one transfer of slack,
        // since the newest transfer's frames are not all present yet.
        //
        // Output: one transfer of slack on top of the lead. Measured worst case
        // over ten minutes on preset=low is +368 frames, so this is ample.
        //
        // Input: two transfers, not one. Frames arrive a whole transfer at a
        // time, but the clock CoreAudio interpolates from runs on smoothly, so
        // just before a transfer lands "now" is already a transfer ahead of
        // what the ring actually holds. One transfer of slack lands exactly on
        // that boundary with nothing left for jitter, and it measured negative
        // at every buffer size -- -10 frames and 613 reads past the end in 25 s
        // at 32 frames, which is the crackle heard while recording. The second
        // transfer is the jitter allowance (in_margin_us in the config).
        RETURN_VALUE(A8DJ_UsbSafetyOffsetFrames(gSampleRate,
                         inAddress->mScope != kAudioObjectPropertyScopeOutput), UInt32);
    case kAudioDevicePropertyZeroTimeStampPeriod:
        RETURN_VALUE(kZeroTimeStampPeriod, UInt32);

    case kAudioObjectPropertyCustomPropertyInfoList: {
        static const AudioServerPlugInCustomPropertyInfo info[] = {
            { kA8DJPropertyControl, kAudioServerPlugInCustomPropertyDataTypeCFPropertyList,
              kAudioServerPlugInCustomPropertyDataTypeNone },
            { kA8DJPropertyStatus, kAudioServerPlugInCustomPropertyDataTypeCFPropertyList,
              kAudioServerPlugInCustomPropertyDataTypeNone },
        };
        UInt32 n = (UInt32)(inDataSize / sizeof(info[0]));
        if (n > 2) n = 2;
        memcpy(outData, info, n * sizeof(info[0]));
        *outDataSize = n * sizeof(info[0]);
        return kAudioHardwareNoError;
    }
    case kA8DJPropertyControl:
    case kA8DJPropertyStatus: {
        if (inDataSize < sizeof(CFPropertyListRef)) return kAudioHardwareBadPropertySizeError;
        CFPropertyListRef d = inAddress->mSelector == kA8DJPropertyControl ? CopyControlDict()
                                                                             : CopyStatusDict();
        if (!d) return kAudioHardwareUnspecifiedError;
        memcpy(outData, &d, sizeof(d));
        *outDataSize = sizeof(d);
        return kAudioHardwareNoError;
    }

    case kAudioDevicePropertyNominalSampleRate:
        RETURN_VALUE(gSampleRate, Float64);

    case kAudioDevicePropertyAvailableNominalSampleRates: {
        UInt32 n = (UInt32)(inDataSize / sizeof(AudioValueRange));
        if (n > kNumSupportedSampleRates) n = kNumSupportedSampleRates;
        AudioValueRange *r = (AudioValueRange *)outData;
        for (UInt32 i = 0; i < n; i++) {
            r[i].mMinimum = kSupportedSampleRates[i];
            r[i].mMaximum = kSupportedSampleRates[i];
        }
        *outDataSize = n * sizeof(AudioValueRange);
        return kAudioHardwareNoError;
    }

    case kAudioObjectPropertyOwnedObjects:
    case kAudioDevicePropertyStreams: {
        AudioObjectID ids[2];
        UInt32 count = 0;
        // Scope decides which streams are visible.
        if (inAddress->mScope == kAudioObjectPropertyScopeGlobal
            || inAddress->mScope == kAudioObjectPropertyScopeInput)
            ids[count++] = kObjectID_Stream_Input;
        if (inAddress->mScope == kAudioObjectPropertyScopeGlobal
            || inAddress->mScope == kAudioObjectPropertyScopeOutput)
            ids[count++] = kObjectID_Stream_Output;

        UInt32 n = (UInt32)(inDataSize / sizeof(AudioObjectID));
        if (n > count) n = count;
        memcpy(outData, ids, n * sizeof(AudioObjectID));
        *outDataSize = n * sizeof(AudioObjectID);
        return kAudioHardwareNoError;
    }

    case kAudioObjectPropertyControlList:
        *outDataSize = 0;
        return kAudioHardwareNoError;

    case kAudioDevicePropertyRelatedDevices: {
        AudioObjectID ids[1] = { kObjectID_Device };
        UInt32 n = (UInt32)(inDataSize / sizeof(AudioObjectID));
        if (n > 1) n = 1;
        memcpy(outData, ids, n * sizeof(AudioObjectID));
        *outDataSize = n * sizeof(AudioObjectID);
        return kAudioHardwareNoError;
    }

    case kAudioObjectPropertyElementName: {
        // Named after the four stereo channels on the hardware (A-D), so
        // DAWs and Audio MIDI Setup show "In B L" instead of "8". Constant
        // strings: the caller releases them, which is a no-op for CFSTR.
        static const CFStringRef in[kChannelsPerDirection] = {
            CFSTR("In A L"), CFSTR("In A R"), CFSTR("In B L"), CFSTR("In B R"),
            CFSTR("In C L"), CFSTR("In C R"), CFSTR("In D L"), CFSTR("In D R") };
        static const CFStringRef out[kChannelsPerDirection] = {
            CFSTR("Out A L"), CFSTR("Out A R"), CFSTR("Out B L"), CFSTR("Out B R"),
            CFSTR("Out C L"), CFSTR("Out C R"), CFSTR("Out D L"), CFSTR("Out D R") };
        UInt32 e = inAddress->mElement - 1;   // validated to 1...8
        RETURN_VALUE(inAddress->mScope == kAudioObjectPropertyScopeInput ? in[e] : out[e], CFStringRef);
    }

    case kAudioDevicePropertyPreferredChannelsForStereo: {
        if (inDataSize < 2 * sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
        ((UInt32 *)outData)[0] = 1;
        ((UInt32 *)outData)[1] = 2;
        *outDataSize = 2 * sizeof(UInt32);
        return kAudioHardwareNoError;
    }

    case kAudioDevicePropertyPreferredChannelLayout: {
        UInt32 need = offsetof(AudioChannelLayout, mChannelDescriptions)
                    + kChannelsPerDirection * sizeof(AudioChannelDescription);
        if (inDataSize < need) return kAudioHardwareBadPropertySizeError;
        AudioChannelLayout *l = (AudioChannelLayout *)outData;
        memset(l, 0, need);
        l->mChannelLayoutTag         = kAudioChannelLayoutTag_UseChannelDescriptions;
        l->mNumberChannelDescriptions = kChannelsPerDirection;
        for (UInt32 i = 0; i < kChannelsPerDirection; i++)
            l->mChannelDescriptions[i].mChannelLabel = kAudioChannelLabel_Discrete_0 + i;
        *outDataSize = need;
        return kAudioHardwareNoError;
    }

    default:
        return kAudioHardwareUnknownPropertyError;
    }
}

/**
 * Properties of the input and output stream objects.
 *
 * @param inObjectID  kObjectID_Stream_Input or kObjectID_Stream_Output.
 * @param inAddress   Property address (already validated).
 * @param inDataSize  Capacity of @p outData.
 * @param outDataSize Receives the bytes written.
 * @param outData     Destination.
 * @return kAudioHardwareNoError, kAudioHardwareBadPropertySizeError, or
 *         kAudioHardwareUnknownPropertyError.
 */
static OSStatus GetStreamProperty(AudioObjectID inObjectID, const AudioObjectPropertyAddress *inAddress,
                                  UInt32 inDataSize, UInt32 *outDataSize, void *outData)
{
    const Boolean isInput = (inObjectID == kObjectID_Stream_Input);

    switch (inAddress->mSelector) {
    case kAudioObjectPropertyBaseClass:   RETURN_VALUE(kAudioObjectClassID, AudioClassID);
    case kAudioObjectPropertyClass:       RETURN_VALUE(kAudioStreamClassID, AudioClassID);
    case kAudioObjectPropertyOwner:       RETURN_VALUE(kObjectID_Device, AudioObjectID);

    case kAudioObjectPropertyOwnedObjects:
        *outDataSize = 0;
        return kAudioHardwareNoError;

    case kAudioStreamPropertyIsActive:
        RETURN_VALUE(isInput ? (gStreamInputActive ? 1 : 0) : (gStreamOutputActive ? 1 : 0), UInt32);
    case kAudioStreamPropertyDirection:
        RETURN_VALUE(isInput ? 1 : 0, UInt32);
    case kAudioStreamPropertyTerminalType:
        RETURN_VALUE(isInput ? kAudioStreamTerminalTypeLine : kAudioStreamTerminalTypeLine, UInt32);
    case kAudioStreamPropertyStartingChannel:
        RETURN_VALUE(1, UInt32);
    case kAudioStreamPropertyLatency:
        RETURN_VALUE(0, UInt32);

    case kAudioStreamPropertyVirtualFormat:
    case kAudioStreamPropertyPhysicalFormat: {
        if (inDataSize < sizeof(AudioStreamBasicDescription))
            return kAudioHardwareBadPropertySizeError;
        FillStreamFormat((AudioStreamBasicDescription *)outData, gSampleRate);
        *outDataSize = sizeof(AudioStreamBasicDescription);
        return kAudioHardwareNoError;
    }

    case kAudioStreamPropertyAvailableVirtualFormats:
    case kAudioStreamPropertyAvailablePhysicalFormats: {
        UInt32 n = (UInt32)(inDataSize / sizeof(AudioStreamRangedDescription));
        if (n > kNumSupportedSampleRates) n = kNumSupportedSampleRates;
        AudioStreamRangedDescription *d = (AudioStreamRangedDescription *)outData;
        for (UInt32 i = 0; i < n; i++) {
            FillStreamFormat(&d[i].mFormat, kSupportedSampleRates[i]);
            d[i].mSampleRateRange.mMinimum = kSupportedSampleRates[i];
            d[i].mSampleRateRange.mMaximum = kSupportedSampleRates[i];
        }
        *outDataSize = n * sizeof(AudioStreamRangedDescription);
        return kAudioHardwareNoError;
    }

    default:
        return kAudioHardwareUnknownPropertyError;
    }
}

/**
 * Fetches a property value. Validates the address, lets the per-object getter
 * write into a 1 KiB local buffer, then copies the result to @p outData.
 *
 * @param inDriver Driver reference; must be this plug-in's.
 * @param inObjectID          Object to ask.
 * @param inClientPID         Unused.
 * @param inAddress           Property address.
 * @param inQualifierDataSize Qualifier size.
 * @param inQualifierData     Qualifier.
 * @param inDataSize          Capacity of @p outData.
 * @param outDataSize         Receives the bytes written (0 on error).
 * @param outData             Destination.
 * @return kAudioHardwareNoError or a kAudioHardware error.
 */
static OSStatus Audio8DJ_GetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID,
                                         pid_t inClientPID, const AudioObjectPropertyAddress *inAddress,
                                         UInt32 inQualifierDataSize, const void *inQualifierData,
                                         UInt32 inDataSize, UInt32 *outDataSize, void *outData)
{
    (void)inClientPID;
    if (inDriver != gDriverRef || inAddress == NULL || outDataSize == NULL || (outData == NULL && inDataSize != 0))
        return kAudioHardwareBadObjectError;
    OSStatus addressError = ValidatePropertyAddress(inObjectID, inAddress);
    if (addressError) return addressError;
    union { max_align_t alignment; UInt8 bytes[1024]; } value;
    UInt32 capacity = inDataSize < sizeof(value.bytes) ? inDataSize : (UInt32)sizeof(value.bytes);
    UInt32 written = 0;
    OSStatus result;
    switch (inObjectID) {
    case kObjectID_PlugIn:
        result = GetPlugInProperty(inAddress, inQualifierDataSize, inQualifierData,
                                   capacity, &written, value.bytes);
        break;
    case kObjectID_Device:
        result = GetDeviceProperty(inAddress, capacity, &written, value.bytes);
        break;
    case kObjectID_Stream_Input:
    case kObjectID_Stream_Output:
        result = GetStreamProperty(inObjectID, inAddress, capacity, &written, value.bytes);
        break;
    default:
        return kAudioHardwareBadObjectError;
    }
    *outDataSize = 0;
    if (result == kAudioHardwareNoError) {
        if (written) memcpy(outData, value.bytes, written);
        *outDataSize = written;
    }
    return result;
}

/**
 * Sets a property: 'hnCT', the nominal sample rate, a stream format or a
 * stream's IsActive.
 *
 * A rate change (directly or via a stream format) is not applied here but
 * requested from the host with RequestDeviceConfigurationChange, carrying the
 * rate as the change action.
 *
 * @param inDriver Driver reference; must be this plug-in's.
 * @param inObjectID          Object to change.
 * @param inClientPID         Unused.
 * @param inAddress           Property address.
 * @param inQualifierDataSize Unused.
 * @param inQualifierData     Unused.
 * @param inDataSize          Size of @p inData.
 * @param inData              New value.
 * @return kAudioHardwareNoError or a kAudioHardware / kAudioDevice error;
 *         kAudioDeviceUnsupportedFormatError for a format other than ours.
 */
static OSStatus Audio8DJ_SetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID,
                                         pid_t inClientPID, const AudioObjectPropertyAddress *inAddress,
                                         UInt32 inQualifierDataSize, const void *inQualifierData,
                                         UInt32 inDataSize, const void *inData)
{
    (void)inClientPID; (void)inQualifierDataSize; (void)inQualifierData;
    if (inDriver != gDriverRef || inAddress == NULL || inData == NULL)
        return kAudioHardwareBadObjectError;

    OSStatus addressError = ValidatePropertyAddress(inObjectID, inAddress);
    if (addressError) return addressError;
    switch (inObjectID) {
    case kObjectID_Device:
        if (inAddress->mSelector == kA8DJPropertyControl)
            return SetControlProperty(inDataSize, inData);
        if (inAddress->mSelector == kAudioDevicePropertyNominalSampleRate) {
            if (inDataSize != sizeof(Float64)) return kAudioHardwareBadPropertySizeError;
            Float64 rate;
            memcpy(&rate, inData, sizeof(rate));
            if (!IsSupportedSampleRate(rate)) return kAudioHardwareIllegalOperationError;
            if (rate != gSampleRate) {
                if (!gHost) return kAudioHardwareIllegalOperationError;
                return gHost->RequestDeviceConfigurationChange(gHost, kObjectID_Device, (UInt64)rate, NULL);
            }
            return kAudioHardwareNoError;
        }
        break;

    case kObjectID_Stream_Input:
    case kObjectID_Stream_Output:
        if (inAddress->mSelector == kAudioStreamPropertyVirtualFormat ||
            inAddress->mSelector == kAudioStreamPropertyPhysicalFormat) {
            if (inDataSize != sizeof(AudioStreamBasicDescription))
                return kAudioHardwareBadPropertySizeError;
            AudioStreamBasicDescription requested;
            memcpy(&requested, inData, sizeof(requested));
            AudioStreamBasicDescription expected;
            FillStreamFormat(&expected, requested.mSampleRate);
            if (!IsSupportedSampleRate(requested.mSampleRate) ||
                requested.mFormatID != expected.mFormatID ||
                requested.mFormatFlags != expected.mFormatFlags ||
                requested.mBytesPerPacket != expected.mBytesPerPacket ||
                requested.mFramesPerPacket != expected.mFramesPerPacket ||
                requested.mBytesPerFrame != expected.mBytesPerFrame ||
                requested.mChannelsPerFrame != expected.mChannelsPerFrame ||
                requested.mBitsPerChannel != expected.mBitsPerChannel)
                return kAudioDeviceUnsupportedFormatError;
            if (requested.mSampleRate == gSampleRate) return kAudioHardwareNoError;
            if (!gHost) return kAudioHardwareIllegalOperationError;
            return gHost->RequestDeviceConfigurationChange(gHost, kObjectID_Device,
                                                           (UInt64)requested.mSampleRate, NULL);
        }
        if (inAddress->mSelector == kAudioStreamPropertyIsActive) {
            if (inDataSize != sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            UInt32 activeValue;
            memcpy(&activeValue, inData, sizeof(activeValue));
            Boolean active = (activeValue != 0);
            Boolean old = inObjectID == kObjectID_Stream_Input
                ? atomic_exchange(&gStreamInputActive, active) : atomic_exchange(&gStreamOutputActive, active);
            if (old != active && gNotifyQueue)
                dispatch_async_f(gNotifyQueue, (void *)(uintptr_t)inObjectID, NotifyActive);
            return kAudioHardwareNoError;
        }
        break;

    default:
        return kAudioHardwareBadObjectError;
    }
    return kAudioHardwareUnknownPropertyError;
}

#pragma mark - IO

/**
 * Starts IO for a client. The first running client resets the clock anchor
 * and starts the USB session (which takes the idle link down).
 *
 * @param inDriver Driver reference; must be this plug-in's.
 * @param inDeviceObjectID Must be the device object.
 * @param inClientID       Client registered with AddDeviceClient.
 * @return kAudioHardwareNoError; kAudioHardwareNotRunningError if the device
 *         is absent, the client unknown or the USB start failed.
 */
static OSStatus Audio8DJ_StartIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID)
{
    if (inDriver != gDriverRef || inDeviceObjectID != kObjectID_Device)
        return kAudioHardwareBadObjectError;
    // Reject absent hardware immediately; serialize concurrent clients so a
    // brief presence scan does not cause a spurious StartIO failure.
    if (!gDevicePresent) return kAudioHardwareNotRunningError;
    pthread_mutex_lock(&gIOMutex);
    Client *c = FindClient(inClientID);
    OSStatus err = kAudioHardwareNoError;
    if (!gDevicePresent || !c) err = kAudioHardwareNotRunningError;
    else if (!c->running) {
        if (gIORunningCount == 0) {
            pthread_mutex_lock(&gStateMutex);
            gTimestampCount = 0;
            gTimestampSeed = 0;
            gAnchorHostTime = mach_absolute_time();
            pthread_mutex_unlock(&gStateMutex);
            if (A8DJ_UsbStart(gSampleRate) != 0) err = kAudioHardwareNotRunningError;
        }
        if (err == kAudioHardwareNoError) {
            c->running = true;
            if (gIORunningCount++ == 0) RunningChanged();
        }
    }
    pthread_mutex_unlock(&gIOMutex);
    return err;
}

/**
 * Stops IO for a client. The last running client stops the USB session; the
 * presence thread brings the idle link back on its next tick.
 *
 * @param inDriver Driver reference; must be this plug-in's.
 * @param inDeviceObjectID Must be the device object.
 * @param inClientID       Client to stop.
 * @return kAudioHardwareNoError or kAudioHardwareBadObjectError.
 */
static OSStatus Audio8DJ_StopIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID)
{
    if (inDriver != gDriverRef || inDeviceObjectID != kObjectID_Device)
        return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&gIOMutex);
    Client *c = FindClient(inClientID);
    if (c && c->running) {
        c->running = false;
        if (--gIORunningCount == 0) {
            A8DJ_UsbStop();
            RunningChanged();
        }
    }
    pthread_mutex_unlock(&gIOMutex);
    return kAudioHardwareNoError;
}

/**
 * Publishes the device clock as zero timestamps every kZeroTimeStampPeriod
 * frames.
 *
 * Derived from the USB engine's frame count and host time: the host time is
 * stepped back to the last period boundary. The pair only moves forward
 * within one seed, so completion jitter cannot move host time backwards.
 * Takes gStateMutex.
 *
 * @param inDriver Driver reference; must be this plug-in's.
 * @param inDeviceObjectID Must be the device object.
 * @param inClientID       Unused.
 * @param outSampleTime    Receives the sample time of the zero timestamp.
 * @param outHostTime      Receives its host time in mach ticks.
 * @param outSeed          Receives the timeline seed.
 * @return kAudioHardwareNoError; kAudioHardwareNotRunningError if not running
 *         or no hardware timestamp exists yet.
 */
static OSStatus Audio8DJ_GetZeroTimeStamp(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID,
                                          UInt32 inClientID, Float64 *outSampleTime, UInt64 *outHostTime,
                                          UInt64 *outSeed)
{
    (void)inClientID;
    if (inDriver != gDriverRef || inDeviceObjectID != kObjectID_Device)
        return kAudioHardwareBadObjectError;
    if (!outSampleTime || !outHostTime || !outSeed)
        return kAudioHardwareIllegalOperationError;
    pthread_mutex_lock(&gStateMutex);
    if (!gDevicePresent || !gIORunningCount) {
        pthread_mutex_unlock(&gStateMutex);
        return kAudioHardwareNotRunningError;
    }
    uint64_t frames, host, seed;
    if (A8DJ_UsbGetClock(&frames, &host, &seed)) {
        uint64_t count = frames / kZeroTimeStampPeriod;
        double delta = (double)(frames % kZeroTimeStampPeriod) * gHostTicksPerFrame;
        if (delta >= 0 && delta < 0x1p64 && host >= (uint64_t)delta) {
            uint64_t zeroHost = host - (uint64_t)delta;
            // Keep the exact same pair throughout one timestamp period. USB
            // completion jitter must not move host time backwards even
            // when sample time had not advanced at all.
            if (seed != gTimestampSeed ||
                (count > gTimestampCount && zeroHost > gAnchorHostTime)) {
                gTimestampCount = count;
                gAnchorHostTime = zeroHost;
                gTimestampSeed = seed;
            }
        }
    }
    // A preempted USB clock writer must not switch us to an unrelated
    // synthetic clock/seed. Reuse the last coherent hardware timestamp.
    if (!gTimestampSeed) {
        pthread_mutex_unlock(&gStateMutex);
        return kAudioHardwareNotRunningError;
    }
    *outSampleTime = (Float64)gTimestampCount * kZeroTimeStampPeriod;
    *outHostTime = gAnchorHostTime;
    *outSeed = gTimestampSeed;
    pthread_mutex_unlock(&gStateMutex);
    return kAudioHardwareNoError;
}

/**
 * The driver does ReadInput and WriteMix, both in place.
 *
 * @param inDriver Driver reference; must be this plug-in's.
 * @param inDeviceObjectID Must be the device object.
 * @param inClientID       Unused.
 * @param inOperationID    IO operation.
 * @param outWillDo        Receives whether the operation is handled (may be NULL).
 * @param outWillDoInPlace Receives true (may be NULL).
 * @return kAudioHardwareNoError or kAudioHardwareBadObjectError.
 */
static OSStatus Audio8DJ_WillDoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID,
                                           UInt32 inClientID, UInt32 inOperationID, Boolean *outWillDo,
                                           Boolean *outWillDoInPlace)
{
    (void)inClientID;
    if (inDriver != gDriverRef) return kAudioHardwareBadObjectError;
    if (inDeviceObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;

    Boolean willDo = false, inPlace = true;
    switch (inOperationID) {
    case kAudioServerPlugInIOOperationReadInput:
    case kAudioServerPlugInIOOperationWriteMix:
        willDo = true;
        break;
    default:
        break;
    }
    if (outWillDo)        *outWillDo = willDo;
    if (outWillDoInPlace) *outWillDoInPlace = inPlace;
    return kAudioHardwareNoError;
}

/**
 * Nothing to do before an IO operation.
 *
 * @return kAudioHardwareNoError or kAudioHardwareBadObjectError.
 */
static OSStatus Audio8DJ_BeginIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID,
                                          UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize,
                                          const AudioServerPlugInIOCycleInfo *inIOCycleInfo)
{
    (void)inClientID; (void)inOperationID; (void)inIOBufferFrameSize; (void)inIOCycleInfo;
    if (inDriver != gDriverRef) return kAudioHardwareBadObjectError;
    if (inDeviceObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;
    return kAudioHardwareNoError;
}

/**
 * Moves one IO buffer between CoreAudio and the USB engine's rings.
 *
 * Runs on the HAL IO thread: realtime, no locks. WriteMix copies the output
 * buffer into the playback ring at mOutputTime; ReadInput fills the buffer
 * from the capture ring at mInputTime, or with silence when the input stream
 * is inactive. Other operations are ignored.
 *
 * @param inDriver Driver reference; must be this plug-in's.
 * @param inDeviceObjectID Must be the device object.
 * @param inStreamObjectID    Output stream for WriteMix, input stream for ReadInput.
 * @param inClientID          Unused.
 * @param inOperationID       IO operation.
 * @param inIOBufferFrameSize Frames in the buffer.
 * @param inIOCycleInfo       Cycle timing.
 * @param ioMainBuffer        Interleaved 8-channel float32 buffer.
 * @param ioSecondaryBuffer   Unused.
 * @return kAudioHardwareNoError; kAudioHardwareIllegalOperationError for a
 *         missing buffer or an invalid sample time; kAudioHardwareBadObjectError
 *         for a wrong object.
 */
static OSStatus Audio8DJ_DoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID,
                                       AudioObjectID inStreamObjectID, UInt32 inClientID, UInt32 inOperationID,
                                       UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo *inIOCycleInfo,
                                       void *ioMainBuffer, void *ioSecondaryBuffer)
{
    (void)inClientID; (void)ioSecondaryBuffer;
    if (inDriver != gDriverRef) return kAudioHardwareBadObjectError;
    if (inDeviceObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;
    if (inOperationID != kAudioServerPlugInIOOperationWriteMix &&
        inOperationID != kAudioServerPlugInIOOperationReadInput) return kAudioHardwareNoError;
    if (!inIOCycleInfo || !ioMainBuffer) return kAudioHardwareIllegalOperationError;
    if ((inOperationID == kAudioServerPlugInIOOperationWriteMix && inStreamObjectID != kObjectID_Stream_Output) ||
        (inOperationID == kAudioServerPlugInIOOperationReadInput && inStreamObjectID != kObjectID_Stream_Input))
        return kAudioHardwareBadObjectError;

    Float32 *buffer = (Float32 *)ioMainBuffer;

    if (inOperationID == kAudioServerPlugInIOOperationWriteMix) {
        Float64 t = inIOCycleInfo->mOutputTime.mSampleTime;
        if (!isfinite(t) || t >= 0x1p64) return kAudioHardwareIllegalOperationError;
        if (gStreamOutputActive && t >= 0.0)
            A8DJ_UsbWritePlayback(buffer, (uint64_t)t, inIOBufferFrameSize);
    } else if (inOperationID == kAudioServerPlugInIOOperationReadInput) {
        Float64 t = inIOCycleInfo->mInputTime.mSampleTime;
        if (!isfinite(t) || t >= 0x1p64) {
            memset(buffer, 0, (size_t)inIOBufferFrameSize * kChannelsPerDirection * sizeof(Float32));
            return kAudioHardwareIllegalOperationError;
        }
        if (gStreamInputActive && t >= 0.0)
            A8DJ_UsbReadCapture(buffer, (uint64_t)t, inIOBufferFrameSize);
        else
            memset(buffer, 0, (size_t)inIOBufferFrameSize * kChannelsPerDirection * sizeof(Float32));
    }
    return kAudioHardwareNoError;
}

/**
 * Nothing to do after an IO operation.
 *
 * @return kAudioHardwareNoError or kAudioHardwareBadObjectError.
 */
static OSStatus Audio8DJ_EndIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID,
                                        UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize,
                                        const AudioServerPlugInIOCycleInfo *inIOCycleInfo)
{
    (void)inClientID; (void)inOperationID; (void)inIOBufferFrameSize; (void)inIOCycleInfo;
    if (inDriver != gDriverRef) return kAudioHardwareBadObjectError;
    if (inDeviceObjectID != kObjectID_Device) return kAudioHardwareBadObjectError;
    return kAudioHardwareNoError;
}
