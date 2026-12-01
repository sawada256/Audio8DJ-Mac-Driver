/**
 * @file a8dj-loopback.c
 * @brief Measure the Audio 8 DJ through a physical loopback cable.
 *
 * Plays a test signal on one output pair and records an input pair through
 * the driver, then reports:
 *   * round-trip latency: the hardware path (sample time out -> sample time
 *     in) and what an app actually waits (adds both safety offsets and two
 *     buffers, taken from the IOProc's own timestamps);
 *   * dropouts: a steady sine is demodulated millisecond by millisecond, and
 *     any millisecond whose level or phase jumps is counted;
 *   * frequency response: white noise, cross-spectrum / auto-spectrum
 *     (Welch), relative to 1 kHz, with coherence so cable noise is visible.
 *
 * Usage: a8dj-loopback [--out 7] [--in 7] [--buffer 64] [--seconds 30]
 *                      [--rate 48000] [--level -12] [--wav file.raw]
 * Channels are 1-based; the pair (n, n+1) is driven. Build: scripts/build.sh
 */

#include <Accelerate/Accelerate.h>
#include <CoreAudio/CoreAudio.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/** Interleaved channels per frame in the first input and output buffer (mBuffers[0]). */
#define CH 8

static AudioObjectID gDev;
static double gRate = 48000;
static int gOut = 6, gIn = 6;         // 0-based first channel of each pair
static double gLevel = 0.25;          // linear peak for the sine
static size_t gTotal;                 // frames of signal
static float *gRef;                   // what was sent, by sample time - base
static float *gRec, *gRec2;           // what came back on in, in+1
static unsigned char *gHave;          // gRec[i] was delivered by an IOProc
static _Atomic int gStarted, gDone;
static double gBase = -1;             // sample time of the first output frame
static _Atomic long gCycles, gTimeJumps, gOverloads;
static double gLastIn = -1, gLastOut = -1;
static _Atomic long gOutInGapMin = 1L << 40, gOutInGapMax = 0; // Tout - Tin per cycle
static UInt32 gBufferFrames;

// Signal plan, in seconds from the first output frame.
#define T_SETTLE   1.0
#define T_CLICKS   3.0     // 1.0 .. 4.0: bursts every 250 ms
#define T_NOISE    10.0    // 4.0 .. 14.0: white noise
#define F_SINE     997.0   // after that: steady sine

/** State of the noise generator; fixed seed, so every run sends the same signal. */
static uint32_t gLcg = 0x12345678u;

/**
 * Returns the next white noise sample from a linear congruential generator.
 *
 * @return Sample in [-1, 1).
 */
static float Noise(void)
{
    gLcg = gLcg * 1664525u + 1013904223u;
    return ((float)(gLcg >> 8) / 8388608.0f - 1.0f);
}

/**
 * Fills gRef with the signal plan: silence, noise bursts, white noise, then the sine.
 *
 * Uses gTotal, gRate and gLevel, so call it after those are set.
 */
static void BuildSignal(void)
{
    size_t clicksEnd = (size_t)((T_SETTLE + T_CLICKS) * gRate);
    size_t noiseEnd = clicksEnd + (size_t)(T_NOISE * gRate);
    size_t period = (size_t)(0.25 * gRate);
    for (size_t i = 0; i < gTotal; i++) {
        float v = 0;
        if (i < (size_t)(T_SETTLE * gRate)) v = 0;
        else if (i < clicksEnd) {
            // 64-sample noise burst: sharp autocorrelation, no ringing guesswork.
            size_t k = (i - (size_t)(T_SETTLE * gRate)) % period;
            v = k < 64 ? 0.5f * Noise() : 0;
        } else if (i < noiseEnd) {
            v = 0.3f * Noise();
        } else {
            v = (float)(gLevel * sin(2 * M_PI * F_SINE * (double)i / gRate));
        }
        gRef[i] = v;
    }
}

/**
 * Device IOProc: plays gRef on the output pair and records the input pair.
 *
 * Both directions are indexed by sample time relative to gBase (the first
 * output frame), so gRef[i] and gRec[i] share one timeline. Also counts
 * cycles, sample time jumps in either direction and the output-minus-input
 * time gap, and sets gDone half a second after the signal ends.
 *
 * @param dev     Device (unused).
 * @param now     Current time (unused).
 * @param inData  Recorded input, CH interleaved channels.
 * @param inTime  Sample time of the first input frame.
 * @param outData Output buffer to fill, CH interleaved channels.
 * @param outTime Sample time of the first output frame.
 * @param ctx     Client data (unused).
 * @return Always noErr.
 */
static OSStatus IOProc(AudioObjectID dev, const AudioTimeStamp *now,
                       const AudioBufferList *inData, const AudioTimeStamp *inTime,
                       AudioBufferList *outData, const AudioTimeStamp *outTime, void *ctx)
{
    (void)dev; (void)now; (void)ctx;
    gCycles++;
    double tin = inTime->mSampleTime, tout = outTime->mSampleTime;
    if (gBase < 0) gBase = tout;
    UInt32 n = outData->mNumberBuffers ? outData->mBuffers[0].mDataByteSize / (CH * sizeof(float)) : 0;
    if (gLastOut >= 0 && fabs(tout - (gLastOut + n)) > 0.5) gTimeJumps++;
    gLastOut = tout;
    long gap = (long)(tout - tin);
    if (gap < gOutInGapMin) gOutInGapMin = gap;
    if (gap > gOutInGapMax) gOutInGapMax = gap;

    if (outData->mNumberBuffers) {
        float *o = outData->mBuffers[0].mData;
        memset(o, 0, outData->mBuffers[0].mDataByteSize);
        for (UInt32 i = 0; i < n; i++) {
            double idx = tout - gBase + i;
            float v = (idx >= 0 && idx < (double)gTotal) ? gRef[(size_t)idx] : 0;
            o[i * CH + gOut] = v;
            o[i * CH + gOut + 1] = v;
        }
        if (tout - gBase > (double)gTotal + gRate * 0.5) gDone = 1;
    }
    if (inData->mNumberBuffers) {
        const float *in = inData->mBuffers[0].mData;
        UInt32 m = inData->mBuffers[0].mDataByteSize / (CH * sizeof(float));
        if (gLastIn >= 0 && fabs(tin - (gLastIn + m)) > 0.5) gTimeJumps++;
        gLastIn = tin;
        for (UInt32 j = 0; j < m; j++) {
            double idx = tin - gBase + j;
            if (idx < 0 || idx >= (double)gTotal) continue;
            gRec[(size_t)idx] = in[j * CH + gIn];
            gRec2[(size_t)idx] = in[j * CH + gIn + 1];
            gHave[(size_t)idx] = 1;
        }
    }
    gStarted = 1;
    return noErr;
}

/**
 * Listener for kAudioDeviceProcessorOverload: counts overloads.
 *
 * @param o Device (unused).
 * @param n Number of addresses (unused).
 * @param a Changed addresses (unused).
 * @param c Listener context (unused).
 * @return Always noErr.
 */
static OSStatus Overload(AudioObjectID o, UInt32 n, const AudioObjectPropertyAddress *a, void *c)
{
    (void)o; (void)n; (void)a; (void)c;
    gOverloads++;
    return noErr;
}

/**
 * Finds the driver's device (UID "hnAudio8DJ:0") among the first 64 CoreAudio devices.
 *
 * @return The device's AudioObjectID, or kAudioObjectUnknown if not found.
 */
static AudioObjectID FindDevice(void)
{
    AudioObjectPropertyAddress a = { kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    UInt32 size = 0;
    AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &a, 0, NULL, &size);
    AudioObjectID ids[64];
    UInt32 count = size / sizeof(AudioObjectID);
    if (count > 64) count = 64;
    size = count * sizeof(AudioObjectID);
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, NULL, &size, ids);
    for (UInt32 i = 0; i < count; i++) {
        CFStringRef uid = NULL;
        UInt32 s = sizeof(uid);
        AudioObjectPropertyAddress u = { kAudioDevicePropertyDeviceUID,
            kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
        if (AudioObjectGetPropertyData(ids[i], &u, 0, NULL, &s, &uid) || !uid) continue;
        Boolean match = CFStringCompare(uid, CFSTR("hnAudio8DJ:0"), 0) == kCFCompareEqualTo;
        CFRelease(uid);
        if (match) return ids[i];
    }
    return kAudioObjectUnknown;
}

/**
 * Reads a UInt32 property of gDev on element main.
 *
 * @param sel   Property selector.
 * @param scope Property scope.
 * @return The value, or 0 if the read fails.
 */
static UInt32 GetU32(AudioObjectPropertySelector sel, AudioObjectPropertyScope scope)
{
    AudioObjectPropertyAddress a = { sel, scope, kAudioObjectPropertyElementMain };
    UInt32 v = 0, s = sizeof(v);
    AudioObjectGetPropertyData(gDev, &a, 0, NULL, &s, &v);
    return v;
}

#pragma mark - Analysis

/**
 * Lag (in frames) of rec relative to ref over [from, to), searched -minLag..maxLag.
 *
 * It can be negative: the published input timeline counts a frame when it
 * reaches the host, so the input clock runs a little behind the moment the
 * converter sampled it. The lag with the largest absolute cross-correlation
 * of gRef and gRec wins.
 *
 * @param from    First reference frame of the window.
 * @param to      End of the window (exclusive).
 * @param minLag  Most negative lag to try, given as a positive number.
 * @param maxLag  Largest lag to try (exclusive).
 * @param outPeak If not NULL, receives the correlation at the best lag
 *                normalized by the reference energy (about 1.0 for unity gain).
 * @return The best lag in frames.
 */
static long FindLag(size_t from, size_t to, long minLag, long maxLag, double *outPeak)
{
    long best = 0; double bestV = 0, energy = 0;
    for (size_t i = from; i < to; i++) energy += (double)gRef[i] * gRef[i];
    for (long lag = -minLag; lag < maxLag; lag++) {
        double acc = 0;
        for (size_t i = from; i < to && (long)i + lag < (long)gTotal; i++)
            acc += (double)gRef[i] * gRec[(long)i + lag];
        if (fabs(acc) > fabs(bestV)) { bestV = acc; best = lag; }
    }
    if (outPeak) *outPeak = energy > 0 ? bestV / energy : 0;
    return best;
}

/**
 * Prints the frequency response and coherence of the white noise section.
 *
 * Welch estimate with 8192-point Hann windows at 50 % overlap; gain is
 * |Sxy| / Sxx per bin, averaged over a band of plus or minus one semitone
 * around each listed frequency and normalized to 1 kHz. Also prints the first
 * -3 dB point above 1 kHz.
 *
 * @param from First reference frame of the noise window.
 * @param to   End of the window (exclusive).
 * @param lag  Hardware lag from FindLag(); gRec is read at index + lag.
 */
static void Response(size_t from, size_t to, long lag)
{
    const int N = 8192, log2n = 13;
    FFTSetup fft = vDSP_create_fftsetup(log2n, kFFTRadix2);
    float *win = malloc(sizeof(float) * N), *a = malloc(sizeof(float) * N), *b = malloc(sizeof(float) * N);
    float *ar = malloc(sizeof(float) * N / 2), *ai = malloc(sizeof(float) * N / 2);
    float *br = malloc(sizeof(float) * N / 2), *bi = malloc(sizeof(float) * N / 2);
    double *pxx = calloc(N / 2, sizeof(double)), *pyy = calloc(N / 2, sizeof(double));
    double *sxr = calloc(N / 2, sizeof(double)), *sxi = calloc(N / 2, sizeof(double));
    vDSP_hann_window(win, N, vDSP_HANN_NORM);
    int segs = 0;
    for (size_t s = from; (long)(s + N) + lag < (long)to; s += N / 2, segs++) {
        for (int i = 0; i < N; i++) { a[i] = gRef[s + i] * win[i]; b[i] = gRec[(long)(s + i) + lag] * win[i]; }
        DSPSplitComplex A = { ar, ai }, B = { br, bi };
        vDSP_ctoz((DSPComplex *)a, 2, &A, 1, N / 2);
        vDSP_ctoz((DSPComplex *)b, 2, &B, 1, N / 2);
        vDSP_fft_zrip(fft, &A, 1, log2n, FFT_FORWARD);
        vDSP_fft_zrip(fft, &B, 1, log2n, FFT_FORWARD);
        for (int k = 1; k < N / 2; k++) {
            pxx[k] += (double)ar[k] * ar[k] + (double)ai[k] * ai[k];
            pyy[k] += (double)br[k] * br[k] + (double)bi[k] * bi[k];
            // Y * conj(X)
            sxr[k] += (double)br[k] * ar[k] + (double)bi[k] * ai[k];
            sxi[k] += (double)bi[k] * ar[k] - (double)br[k] * ai[k];
        }
    }
    double binHz = gRate / N;
    int k1k = (int)lround(1000.0 / binHz);
    double ref = 0;
    for (int k = k1k - 2; k <= k1k + 2; k++) ref += sqrt(sxr[k] * sxr[k] + sxi[k] * sxi[k]) / pxx[k];
    ref /= 5;
    printf("\nfrequency response (re 1 kHz, %d segments averaged, band average):\n", segs);
    printf("   frequency   gain     coherence\n");
    static const double bands[] = { 20, 30, 50, 100, 200, 500, 1000, 2000, 4000, 6000, 8000, 10000,
                                    12000, 14000, 16000, 17000, 18000, 19000, 20000, 21000, 22000,
                                    23000, 30000, 40000, 44000 };
    for (size_t bi2 = 0; bi2 < sizeof(bands) / sizeof(bands[0]); bi2++) {
        double f = bands[bi2];
        if (f >= gRate / 2 * 0.98) break;
        double lo = f / pow(2, 1.0 / 12), hi = f * pow(2, 1.0 / 12);
        double g = 0, coh = 0; int nb = 0;
        for (int k = 1; k < N / 2; k++) {
            double fk = k * binHz;
            if (fk < lo || fk > hi) continue;
            double mag = sqrt(sxr[k] * sxr[k] + sxi[k] * sxi[k]);
            g += mag / pxx[k];
            coh += mag * mag / (pxx[k] * pyy[k]);
            nb++;
        }
        if (!nb) continue;
        printf("  %7.0f Hz  %+7.2f dB   %.3f\n", f, 20 * log10(g / nb / ref), coh / nb);
    }
    // -3 dB point above 1 kHz.
    for (int k = k1k; k < N / 2; k++) {
        double mag = sqrt(sxr[k] * sxr[k] + sxi[k] * sxi[k]) / pxx[k];
        if (20 * log10(mag / ref) < -3) { printf("  -3 dB point: about %.0f Hz\n", k * binHz); break; }
    }
    vDSP_destroy_fftsetup(fft);
    free(win); free(a); free(b); free(ar); free(ai); free(br); free(bi);
    free(pxx); free(pyy); free(sxr); free(sxi);
}

/**
 * Demodulate the sine one millisecond at a time against the reference.
 *
 * A dropout, a repeated or skipped chunk, all show as a level or phase step.
 * A block counts as disturbed when its level differs from the mean by more
 * than 1 dB or its phase by more than 10 degrees; consecutive disturbed blocks
 * count as one event, and the first ten events are printed. Blocks containing
 * frames no IOProc delivered are counted as missing.
 *
 * @param from First reference frame of the sine window.
 * @param to   End of the window (exclusive).
 * @param lag  Hardware lag from FindLag(); gRec is read at index + lag.
 */
static void Dropouts(size_t from, size_t to, long lag)
{
    size_t blk = (size_t)(gRate / 1000);
    size_t nb = (size_t)(((long)to - (long)from - (lag > 0 ? lag : 0)) / (long)blk);
    double *amp = malloc(sizeof(double) * nb), *ph = malloc(sizeof(double) * nb);
    int *missing = calloc(nb, sizeof(int));
    for (size_t b = 0; b < nb; b++) {
        double ci = 0, cq = 0, ri = 0, rq = 0;
        for (size_t i = 0; i < blk; i++) {
            size_t t = from + b * blk + i;
            double w = 2 * M_PI * F_SINE * (double)t / gRate;
            double x = gRec[(long)t + lag];
            if (!gHave[(long)t + lag]) missing[b] = 1;
            ci += x * cos(w); cq += x * sin(w);
            ri += gRef[t] * cos(w); rq += gRef[t] * sin(w);
        }
        amp[b] = sqrt(ci * ci + cq * cq) / sqrt(ri * ri + rq * rq);
        ph[b] = atan2(cq, ci) - atan2(rq, ri);
    }
    // Reference level/phase: mean level and circular mean phase over all blocks.
    double sa = 0, sc = 0, ss = 0;
    for (size_t b = 0; b < nb; b++) { sa += amp[b]; sc += cos(ph[b]); ss += sin(ph[b]); }
    double ma = sa / nb, mp = atan2(ss, sc);
    int events = 0, inEvent = 0, missingBlocks = 0;
    double worstDb = 0, worstPh = 0;
    for (size_t b = 0; b < nb; b++) {
        double db = 20 * log10(amp[b] / ma + 1e-12);
        double dp = remainder(ph[b] - mp, 2 * M_PI) * 180 / M_PI;
        int bad = fabs(db) > 1.0 || fabs(dp) > 10.0;
        if (missing[b]) missingBlocks++;
        if (bad) {
            if (fabs(db) > fabs(worstDb)) worstDb = db;
            if (fabs(dp) > fabs(worstPh)) worstPh = dp;
            if (!inEvent) {
                events++;
                if (events <= 10)
                    printf("  dropout candidate t=%.3f s  level %+.1f dB  phase %+.0f deg\n",
                           (double)(from + b * blk) / gRate, db, dp);
            }
        }
        inEvent = bad;
    }
    printf("\ndropout check (%.0f Hz sine, %.1f s, 1 ms blocks):\n", F_SINE, (double)(nb * blk) / gRate);
    printf("  disturbed blocks: %d  max level change %+.1f dB  max phase change %+.0f deg  missing blocks %d\n",
           events, worstDb, worstPh, missingBlocks);
    printf("  sine gain %.2f dB (sent %.1f dBFS)\n", 20 * log10(ma), 20 * log10(gLevel));
    free(amp); free(ph); free(missing);
}

/**
 * Parses options, runs the measurement and prints latency, response and dropout results.
 *
 * Sets the device's sample rate (waiting up to 4 s for it to apply) and buffer
 * size, plays and records the whole signal, then analyses the recording.
 * --seconds is raised to at least 19 s so every signal section fits.
 *
 * @param argc Argument count.
 * @param argv Options as "--name value" pairs (see file header).
 * @return 0 on success, 1 if the device is missing, the rate cannot be set or
 *         IO cannot start, 2 for an unknown option or bad channel.
 */
int main(int argc, char **argv)
{
    UInt32 buffer = 64;
    double seconds = 30, levelDb = -12;
    const char *wav = NULL;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--out")) gOut = atoi(argv[i + 1]) - 1;
        else if (!strcmp(argv[i], "--in")) gIn = atoi(argv[i + 1]) - 1;
        else if (!strcmp(argv[i], "--buffer")) buffer = (UInt32)atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--seconds")) seconds = atof(argv[i + 1]);
        else if (!strcmp(argv[i], "--rate")) gRate = atof(argv[i + 1]);
        else if (!strcmp(argv[i], "--level")) levelDb = atof(argv[i + 1]);
        else if (!strcmp(argv[i], "--wav")) wav = argv[i + 1];
        else { fprintf(stderr, "unknown option %s\n", argv[i]); return 2; }
    }
    if (gOut < 0 || gOut > CH - 2 || gIn < 0 || gIn > CH - 2) { fprintf(stderr, "bad channel\n"); return 2; }
    double minSeconds = T_SETTLE + T_CLICKS + T_NOISE + 5;
    if (seconds < minSeconds) seconds = minSeconds;
    gLevel = pow(10, levelDb / 20);

    gDev = FindDevice();
    if (gDev == kAudioObjectUnknown) { fprintf(stderr, "hn Audio 8 DJ not found\n"); return 1; }
    AudioObjectPropertyAddress ra = { kAudioDevicePropertyNominalSampleRate,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    Float64 cur = 0; UInt32 sz = sizeof(cur);
    AudioObjectGetPropertyData(gDev, &ra, 0, NULL, &sz, &cur);
    if (cur != gRate) {
        AudioObjectSetPropertyData(gDev, &ra, 0, NULL, sizeof(gRate), &gRate);
        for (int i = 0; i < 40 && cur != gRate; i++) {
            usleep(100000);
            sz = sizeof(cur);
            AudioObjectGetPropertyData(gDev, &ra, 0, NULL, &sz, &cur);
        }
        if (cur != gRate) { fprintf(stderr, "cannot set the sample rate to %.0f\n", gRate); return 1; }
    }
    AudioObjectPropertyAddress ba = { kAudioDevicePropertyBufferFrameSize,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    AudioObjectSetPropertyData(gDev, &ba, 0, NULL, sizeof(buffer), &buffer);
    sz = sizeof(gBufferFrames);
    AudioObjectGetPropertyData(gDev, &ba, 0, NULL, &sz, &gBufferFrames);
    AudioObjectPropertyAddress oa = { kAudioDeviceProcessorOverload,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    AudioObjectAddPropertyListener(gDev, &oa, Overload, NULL);

    gTotal = (size_t)(seconds * gRate);
    gRef = calloc(gTotal, sizeof(float));
    gRec = calloc(gTotal, sizeof(float));
    gRec2 = calloc(gTotal, sizeof(float));
    gHave = calloc(gTotal, 1);
    BuildSignal();

    UInt32 latIn = GetU32(kAudioDevicePropertyLatency, kAudioObjectPropertyScopeInput);
    UInt32 latOut = GetU32(kAudioDevicePropertyLatency, kAudioObjectPropertyScopeOutput);
    UInt32 safIn = GetU32(kAudioDevicePropertySafetyOffset, kAudioObjectPropertyScopeInput);
    UInt32 safOut = GetU32(kAudioDevicePropertySafetyOffset, kAudioObjectPropertyScopeOutput);
    printf("hn Audio 8 DJ  %.0f Hz  buffer %u  out %d-%d -> in %d-%d  %.0f s\n",
           gRate, gBufferFrames, gOut + 1, gOut + 2, gIn + 1, gIn + 2, seconds);
    printf("reported: safety in=%u out=%u  latency in=%u out=%u\n", safIn, safOut, latIn, latOut);

    AudioDeviceIOProcID proc = NULL;
    if (AudioDeviceCreateIOProcID(gDev, IOProc, NULL, &proc) || AudioDeviceStart(gDev, proc)) {
        fprintf(stderr, "cannot start IO\n");
        return 1;
    }
    while (!gDone) usleep(100000);
    AudioDeviceStop(gDev, proc);
    AudioDeviceDestroyIOProcID(gDev, proc);
    AudioObjectRemovePropertyListener(gDev, &oa, Overload, NULL);

    if (wav) {
        FILE *f = fopen(wav, "wb");
        if (f) {
            for (size_t i = 0; i < gTotal; i++) { fwrite(&gRef[i], 4, 1, f); fwrite(&gRec[i], 4, 1, f); }
            fclose(f);
            printf("raw data (float32, ref/rec interleaved): %s\n", wav);
        }
    }

    float peak = 0;
    for (size_t i = 0; i < gTotal; i++) if (fabsf(gRec[i]) > peak) peak = fabsf(gRec[i]);
    printf("input peak %.1f dBFS%s\n", 20 * log10(peak + 1e-12),
           peak > 0.89f ? "  (may clip: lower the output volume)" :
           peak < 0.01f ? "  (almost no signal: check cabling and volume)" : "");

    size_t c0 = (size_t)(T_SETTLE * gRate), c1 = (size_t)((T_SETTLE + T_CLICKS) * gRate);
    double corr = 0;
    long lag = FindLag(c0, c1, (long)(0.02 * gRate), (long)(0.1 * gRate), &corr);
    double cross = 0, e1 = 0;
    for (size_t i = c0; (long)i + lag < (long)c1; i++) {
        cross += (double)gRec2[(long)i + lag] * gRec2[(long)i + lag];
        e1 += (double)gRec[(long)i + lag] * gRec[(long)i + lag];
    }
    printf("\nlatency:\n");
    printf("  hardware path (output sample time -> input sample time): %ld frames = %.3f ms (correlation %.2f)\n",
           lag, lag / gRate * 1000, corr);
    printf("  IOProc output time - input time: %ld .. %ld frames\n", (long)gOutInGapMin, (long)gOutInGapMax);
    long app = lag + (long)gOutInGapMax;
    printf("  round trip as seen by apps ~ %ld frames = %.2f ms\n", app, app / gRate * 1000);
    printf("  (sum of reported values = safety %u + %u + latency %u + %u + buffer 2x%u = %u frames)\n",
           safIn, safOut, latIn, latOut, gBufferFrames,
           safIn + safOut + latIn + latOut + 2 * gBufferFrames);
    printf("  level ratio of inputs %d and %d: %.1f dB (same signal on both, about 0 dB is normal)\n",
           gIn + 2, gIn + 1, 10 * log10((cross + 1e-20) / (e1 + 1e-20)));
    printf("IO cycles %ld  time jumps %ld  CoreAudio overloads %ld\n",
           (long)gCycles, (long)gTimeJumps, (long)gOverloads);

    size_t n0 = c1, n1 = c1 + (size_t)(T_NOISE * gRate);
    // Analyses index rec at t + lag; shift the window so that stays in range.
    size_t shift = lag < 0 ? (size_t)(-lag) : 0;
    Response(n0 + shift, n1, lag);
    Dropouts(n1 + shift + (size_t)(0.2 * gRate), gTotal - (size_t)(0.1 * gRate), lag);
    return 0;
}
