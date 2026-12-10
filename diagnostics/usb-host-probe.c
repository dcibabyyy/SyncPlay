/* QNX USB host probe for the host-mode wired CarPlay question.
 *
 * --inventory        Connects to io-usb as a client, attaches to the first
 *                    Apple device and reports its descriptors, the active
 *                    configuration (standard GET_CONFIGURATION) and the
 *                    usbmuxd USB mode (vendor IN 0x45). It sends nothing
 *                    that changes the device state.
 * --carplay-request  Does the same, then sends the CarPlay configuration
 *                    vendor request (IN 0x52, value 0, index 4) and reports
 *                    whether the iPhone re-enumerates with an NCM function.
 *                    The iPhone's existing USB sessions restart. It never
 *                    selects a configuration or opens a data pipe.
 * --carplay-select   Also selects the CarPlay configuration (6, else 5).
 * --usbmux-query     Also opens USBMUX on that configuration and asks
 *                    lockdownd for QueryType and ProductVersion.
 * --lockdown-pair    Also pairs with lockdownd (revision 13): the owner
 *                    taps Trust and enters the passcode on the iPhone. The
 *                    pair record, private keys included, is written only to
 *                    $SYNCPLAY_PAIR_RECORD on the owner's drive and is never
 *                    printed. A record already there is tried first with
 *                    StartSession.
 *
 * Output is key=value lines with hex IDs and class triplets only. Strings
 * and serial numbers are never requested.
 */
#define _QNX_SOURCE 1

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <fcntl.h>
#include <strings.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/statvfs.h>

#include <sys/usb100.h>
#include <sys/usbdi.h>

#include <openssl/crypto.h>
#include <openssl/rand.h>

#include "iap2-control.h"
#include "iap2-link.h"
#include "identity-loader.h"
#include "local-identity-provider.h"
#include "ncm.h"
#include "lockdown-pair.h"
#include "lockdown-tls.h"
#include "usbmux.h"
#include "airplay-crypto.h"
#include "airplay-pairing.h"
#include "airplay-receiver.h"
#include "airplay-screen.h"
#include "mp4-writer.h"
#include "mpegts.h"
#include "bplist.h"

/* Host tests shorten these windows; the APIM build uses the defaults. */
#ifndef SYNCPLAY_USB_INSERTION_WAIT_SECONDS
#define SYNCPLAY_USB_INSERTION_WAIT_SECONDS 90
#endif
#ifndef SYNCPLAY_USB_ATTACH_WINDOW_MS
#define SYNCPLAY_USB_ATTACH_WINDOW_MS 60000
#endif
#ifndef SYNCPLAY_USB_REATTACH_WINDOW_MS
#define SYNCPLAY_USB_REATTACH_WINDOW_MS 20000
#endif
/* The 2026-11-28 r4 run left only the wrapper's first line: the probe's
 * buffered output was lost when the drive came out while it still ran. The
 * probe now flushes and syncs every line and stops itself before the owner's
 * three-minute wait ends. */
#ifndef SYNCPLAY_USB_STATUS_PATH
#define SYNCPLAY_USB_STATUS_PATH "/fs/tmpfs/syncplay-usb-status.txt"
#endif
#ifndef SYNCPLAY_USB_WATCHDOG_SECONDS
#define SYNCPLAY_USB_WATCHDOG_SECONDS 170
#endif
/* Pairing waits for the owner to tap Trust and enter the passcode, so its
 * watchdog is longer. It stays below the 240-second safety net that
 * resumes Ford's paused processes. */
#ifndef SYNCPLAY_USB_PAIR_WATCHDOG_SECONDS
#define SYNCPLAY_USB_PAIR_WATCHDOG_SECONDS 230
#endif
#ifndef SYNCPLAY_USB_PAIR_WINDOW_MS
#define SYNCPLAY_USB_PAIR_WINDOW_MS 100000
#endif
/* Listen windows after iAP2, MFi, the control bring-up and NCM (revision
 * 24: shortened by the host fixture, which waited minutes on them). */
#ifndef SYNCPLAY_IAP2_LISTEN_MS
#define SYNCPLAY_IAP2_LISTEN_MS 8000
#endif
#ifndef SYNCPLAY_MFI_AFTER_SUCCESS_MS
#define SYNCPLAY_MFI_AFTER_SUCCESS_MS 6000
#endif
#ifndef SYNCPLAY_CONTROL_LISTEN_MS
#define SYNCPLAY_CONTROL_LISTEN_MS 12000
#endif
#ifndef SYNCPLAY_NCM_LISTEN_MS
#define SYNCPLAY_NCM_LISTEN_MS 20000
#endif

enum {
    APPLE_VENDOR = 0x05ac,
    REQUEST_GET_CONFIGURATION = 0x08,
    REQUEST_GET_DESCRIPTOR = 0x06,
    REQUEST_GET_USB_MODE = 0x45,
    REQUEST_CARPLAY_CONFIGURATION = 0x52,
    CARPLAY_CONFIGURATION_INDEX = 0x0004,
    CONTROL_TIMEOUT_MS = 1000,
    /* The owner may plug the drive in first and the iPhone afterwards: the
     * 2026-11-28 runs found a free interface only shortly after enumeration,
     * before the OEM audio path claimed interfaces 0 and 1. */
    INSERTION_WAIT_SECONDS = SYNCPLAY_USB_INSERTION_WAIT_SECONDS,
    ATTACH_WINDOW_MS = SYNCPLAY_USB_ATTACH_WINDOW_MS,
    ATTACH_POLL_MS = 50,
    TRANSFER_WAIT_MS = 5000,
    POLL_INTERVAL_MS = 20,
    MAX_INSTANCES = 32,
    INTERFACE_SETTLE_MS = 500,
    /* libusbdi runs its event thread at this priority. Zero is the QNX idle
     * priority; the first APIM run saw no transfer completions with it. */
    EVENT_PRIORITY = 21,
    REENUMERATION_WAIT_SECONDS = 15,
    MAX_CONFIGURATION_VALUE = 8,
    MAX_INTERFACE_NUMBER = 16,
    MAX_ALTERNATE_SETTING = 8
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
/* io-usb reports a configured device once per interface. The 2026-11-28 APIM
 * run showed config 2 / interface 2, the HID interface Ford's iAP2 driver
 * holds, so every announced instance is kept and tried in turn. */
static usbd_device_instance_t instances[MAX_INSTANCES];
static long inserted_t_ms[MAX_INSTANCES];
static unsigned insertions;
static unsigned removals;
/* Revision 46: the always-on mode (SYNCPLAY_ALWAYS_ON=1, the drive left in
 * the car). The live session has no time limit and no watchdog once the
 * first picture is in; it ends when the iPhone is unplugged (an Apple
 * removal) or stops answering the timing exchange for 20 s. */
static int always_on;
static int audio_enabled; /* revision 64: SYNCPLAY_AUDIO=1 */
static long always_alive_ms;
static unsigned always_removals_seen;
static int transfer_done;
static const char *completion = "none";

/* The r5 vehicle run found every interface busy from the first poll, 500 ms
 * after the announcement. OEM drivers attach inside their own insertion
 * callbacks, so the probe now does the same while early attach is armed. */
static long elapsed_since_start(void);
static int early_armed = 1;
static struct usbd_device *early_device;
static usbd_device_instance_t early_instance;
static unsigned early_tries;
static unsigned early_busy;

/* Revision 11: the r10 run saw configuration 6 withdrawn about 65 ms after
 * selection. Attach to its USBMUX interface from the announcement itself,
 * before anything can restore Ford's configuration. */
static int usbmux_target_armed;
static int usbmux_target_config = -1;
static int usbmux_target_interface = -1;
static struct usbd_device *usbmux_early_device;
static int usbmux_early_status = -1;
static long usbmux_early_t_ms;

static void on_insertion(struct usbd_connection *connection, usbd_device_instance_t *instance)
{
    int armed, usbmux_target;

    if (instance->ident.vendor != APPLE_VENDOR)
        return;
    pthread_mutex_lock(&lock);
    usbmux_target = usbmux_target_armed && usbmux_early_device == NULL &&
                    instance->config == (_Uint32t)usbmux_target_config &&
                    instance->iface == (_Uint32t)usbmux_target_interface;
    pthread_mutex_unlock(&lock);
    if (usbmux_target) {
        struct usbd_device *device = NULL;
        int status = usbd_attach(connection, instance, 0, &device);
        long now = elapsed_since_start();

        pthread_mutex_lock(&lock);
        usbmux_early_status = status;
        usbmux_early_t_ms = now;
        if (status == EOK && usbmux_early_device == NULL) {
            usbmux_early_device = device;
            device = NULL;
        }
        pthread_mutex_unlock(&lock);
        if (device != NULL)
            usbd_detach(device);
    }
    pthread_mutex_lock(&lock);
    armed = early_armed && early_device == NULL;
    pthread_mutex_unlock(&lock);
    if (armed) {
        struct usbd_device *device = NULL;
        int status = usbd_attach(connection, instance, 0, &device);

        pthread_mutex_lock(&lock);
        early_tries++;
        if (status == EOK) {
            if (early_armed && early_device == NULL) {
                early_device = device;
                early_instance = *instance;
                device = NULL;
            }
        } else if (status == EBUSY) {
            early_busy++;
        }
        pthread_mutex_unlock(&lock);
        if (device != NULL)
            usbd_detach(device);
    }
    {
        long now = elapsed_since_start();

        pthread_mutex_lock(&lock);
        if (insertions < MAX_INSTANCES) {
            instances[insertions] = *instance;
            inserted_t_ms[insertions] = now;
        }
        insertions++;
        pthread_cond_broadcast(&changed);
        pthread_mutex_unlock(&lock);
    }
}

/* Take the device attached by the insertion callback, if any, and disarm
 * early attach. Prints how the callback attempts went. */
static struct usbd_device *take_early_device(const char *label)
{
    struct usbd_device *device;
    usbd_device_instance_t instance;
    unsigned tries, busy;

    pthread_mutex_lock(&lock);
    device = early_device;
    instance = early_instance;
    tries = early_tries;
    busy = early_busy;
    early_device = NULL;
    /* Stay armed while nothing is attached, so a replugged iPhone is still
     * caught from its insertion callback during the polling window. */
    if (device != NULL)
        early_armed = 0;
    pthread_mutex_unlock(&lock);
    printf("%s_callback_attach tries=%u busy=%u result=%s t_ms=%ld\n", label, tries, busy,
           device != NULL ? "ok" : "none", elapsed_since_start());
    if (device != NULL)
        printf("%s_attach=ok via=callback config=0x%x iface=0x%x\n", label,
               (unsigned)instance.config, (unsigned)instance.iface);
    return device;
}

static void arm_early_attach(void)
{
    pthread_mutex_lock(&lock);
    early_armed = 1;
    early_device = NULL;
    early_tries = early_busy = 0;
    pthread_mutex_unlock(&lock);
}

/* Removed instances with their arrival time, so a report can show what
 * io-usb withdrew after a configuration change (revision 10). */
static usbd_device_instance_t removed[MAX_INSTANCES];
static long removed_t_ms[MAX_INSTANCES];

static void on_removal(struct usbd_connection *connection, usbd_device_instance_t *instance)
{
    long now = elapsed_since_start();

    (void)connection;
    pthread_mutex_lock(&lock);
    if (instance->ident.vendor == APPLE_VENDOR) {
        if (removals < MAX_INSTANCES) {
            removed[removals] = *instance;
            removed_t_ms[removals] = now;
        }
        removals++;
        pthread_cond_broadcast(&changed);
    }
    pthread_mutex_unlock(&lock);
}

/* Print every announcement and removal since the given counts. */
static void print_usb_events(const char *label, unsigned first_insertion, unsigned first_removal)
{
    unsigned i;

    pthread_mutex_lock(&lock);
    for (i = first_insertion; i < insertions && i < MAX_INSTANCES; i++)
        printf("%s_announced=gen%u dev%u config=%u iface=%u t_ms=%ld\n", label,
               (unsigned)instances[i].generation, (unsigned)instances[i].devno,
               (unsigned)instances[i].config, (unsigned)instances[i].iface, inserted_t_ms[i]);
    for (i = first_removal; i < removals && i < MAX_INSTANCES; i++)
        printf("%s_removed=gen%u dev%u config=%u iface=%u t_ms=%ld\n", label,
               (unsigned)removed[i].generation, (unsigned)removed[i].devno,
               (unsigned)removed[i].config, (unsigned)removed[i].iface, removed_t_ms[i]);
    pthread_mutex_unlock(&lock);
}

static void deadline_after(struct timespec *deadline, int seconds)
{
    clock_gettime(CLOCK_REALTIME, deadline);
    deadline->tv_sec += seconds;
}

static void pause_ms(long milliseconds);

static struct timespec started;

static long elapsed_since_start(void)
{
    struct timespec now;

    clock_gettime(CLOCK_MONOTONIC, &now);
    return (long)(now.tv_sec - started.tv_sec) * 1000L +
           (now.tv_nsec - started.tv_nsec) / 1000000L;
}

/* Push everything printed so far to the report file on the USB drive. */
static void checkpoint(const char *milestone)
{
    if (milestone != NULL)
        printf("milestone=%s t_ms=%ld\n", milestone, elapsed_since_start());
    fflush(stdout);
    fsync(STDOUT_FILENO);
}

/* Tell the SyncPlay Monitor app what the owner should do now. The file is
 * replaced atomically so the app never reads half a state. */
static void monitor_state_detail(const char *state, const char *detail)
{
    char temporary[sizeof(SYNCPLAY_USB_STATUS_PATH) + 4];
    FILE *file;

    snprintf(temporary, sizeof(temporary), "%s.tmp", SYNCPLAY_USB_STATUS_PATH);
    file = fopen(temporary, "w");
    if (file == NULL)
        return;
    fprintf(file, "state=%s\ndetail=%s\nt_ms=%ld\n", state, detail, elapsed_since_start());
    if (fclose(file) == 0)
        rename(temporary, SYNCPLAY_USB_STATUS_PATH);
}

static void monitor_state(const char *state)
{
    monitor_state_detail(state, "");
}

static void on_watchdog(int signal_number)
{
    static const char message[] = "usb_probe_result=watchdog_timeout\n";
    ssize_t ignored;

    (void)signal_number;
    ignored = write(STDOUT_FILENO, message, sizeof(message) - 1);
    (void)ignored;
    fsync(STDOUT_FILENO);
    _exit(3);
}

/* Wait until more than `seen` insertions were recorded, then let the other
 * interfaces of the same device be announced. */
static int wait_for_insertion(unsigned seen, int seconds)
{
    struct timespec deadline;
    int found;

    deadline_after(&deadline, seconds);
    pthread_mutex_lock(&lock);
    while (insertions <= seen &&
           pthread_cond_timedwait(&changed, &lock, &deadline) != ETIMEDOUT) {
    }
    found = insertions > seen;
    pthread_mutex_unlock(&lock);
    if (found)
        pause_ms(INTERFACE_SETTLE_MS);
    return found;
}

static void pause_ms(long milliseconds)
{
    struct timespec delay;

    delay.tv_sec = milliseconds / 1000;
    delay.tv_nsec = (milliseconds % 1000) * 1000000L;
    nanosleep(&delay, NULL);
}

static void on_transfer(struct usbd_urb *urb, struct usbd_pipe *pipe, void *handle)
{
    (void)urb;
    (void)pipe;
    (void)handle;
    pthread_mutex_lock(&lock);
    transfer_done = 1;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
}

/* One bulk transfer. IN returns 0 when the device sent nothing before the
 * timeout. Returns the byte count, or -1 with a short reason. */
/* Revision 41: an IN transfer that timed out after part of a block had
 * arrived returns those bytes (r40 dropped them: 60 resyncs and 245 kB
 * skipped in the car). r41 did it for every IN pipe and the iPhone never
 * connected in the car (its report was lost). Revision 42: only for the
 * pipe the NCM reader names (partial_pipe), only when fewer bytes than
 * asked are reported, and the first events are printed (sizes and
 * status only) to see what QNX really returns. */
static struct usbd_pipe *partial_pipe;
static int partial_last;
static unsigned long in_partial_reads, in_partial_bytes, in_partial_ignored, in_partial_full;
/* Revision 43: r42's car run had no partial read at all, yet 46 resyncs
 * (about one read's worth of bytes each). How every NCM read ended:
 * completed, timed out empty, or no status from usbd_urb_status (the
 * branch that returned 0 for IN and dropped whatever had arrived; QNX
 * reported status 0x06000000 there). A no-status read on the NCM pipe that
 * reports fewer bytes than asked is now handled like a partial read (same
 * plausibility checks and switch-off), and a read that reports nothing but
 * left a block header in the buffer is counted. */
static struct usbd_pipe *stats_pipe;
static unsigned long in_complete, in_timeout_empty, in_nostatus, in_nostatus_with_bytes;
static unsigned long in_nostatus_bytes, in_header_unreported, in_header_recovered;
static unsigned in_nostatus_events;

/* Revision 45: r44 saw 11 reads that reported no bytes but left a block
 * header in the buffer (cleared before each read): the block arrived and
 * QNX lost its length. Take the length from the header when it is a sane
 * NTB16 header whose first NDP16 ("NCM0") lies inside the block; the
 * stream parser checks the rest, and TCP/UDP checksums each datagram. */
static int header_block_length(const unsigned char *buffer, unsigned length)
{
    unsigned header, block, ndp;

    if (length < 28)
        return 0;
    header = (unsigned)buffer[4] | ((unsigned)buffer[5] << 8);
    block = (unsigned)buffer[8] | ((unsigned)buffer[9] << 8);
    ndp = (unsigned)buffer[10] | ((unsigned)buffer[11] << 8);
    if (header != 12 || block < 28 || block > length || ndp < 12 || ndp + 16 > block ||
        memcmp(buffer + ndp, "NCM0", 4) != 0)
        return 0;
    return (int)block;
}
/* A bulk transfer, or (revision 23) an interrupt IN transfer. */
static int pipe_transfer(struct usbd_pipe *pipe, struct usbd_urb *urb, int in, int interrupt,
                         unsigned char *buffer, unsigned length, unsigned timeout_ms,
                         const char **reason)
{
    _Uint32t status = 0;
    _Uint32t transferred = 0;
    int done = 0;

    int setup = interrupt
        ? usbd_setup_interrupt(urb, URB_DIR_IN | URB_SHORT_XFER_OK, buffer, length)
        : usbd_setup_bulk(urb, (in ? URB_DIR_IN : URB_DIR_OUT) | URB_SHORT_XFER_OK, buffer, length);

    if (setup != EOK) {
        *reason = "setup_failed";
        return -1;
    }
    pthread_mutex_lock(&lock);
    transfer_done = 0;
    pthread_mutex_unlock(&lock);
    if (usbd_io(urb, pipe, on_transfer, NULL, timeout_ms) != EOK) {
        *reason = "io_failed";
        return -1;
    }
    /* Revision 39: wait on the completion callback in 1 ms slices and
     * check the URB status between them. r38 slept 20 ms before its first
     * check, so every NCM read took at least 20 ms, and the CarPlay screen
     * came in at about 37 kB/s (1,079 reads in 24 s, 9 pictures a second). */
    {
        /* Revision 62: the r60 car run froze the picture for 5 s when one
         * NCM read never completed (no_completion after 5011 ms). The NCM
         * pipe now gets 250 ms past its own timeout before the abort. */
        long started = elapsed_since_start(),
             limit = (long)timeout_ms + (pipe == stats_pipe ? 250 : TRANSFER_WAIT_MS);

        for (;;) {
            pthread_mutex_lock(&lock);
            if (!transfer_done) {
                struct timespec until;

                clock_gettime(CLOCK_REALTIME, &until);
                until.tv_nsec += 1000000L;
                if (until.tv_nsec >= 1000000000L) {
                    until.tv_sec++;
                    until.tv_nsec -= 1000000000L;
                }
                (void)pthread_cond_timedwait(&changed, &lock, &until);
            }
            done = transfer_done;
            pthread_mutex_unlock(&lock);
            if (done || (usbd_urb_status(urb, &status, &transferred) == EOK &&
                         (status & USBD_URB_STATUS_MASK) != USBD_STATUS_INPROG)) {
                done = 1;
                break;
            }
            if (elapsed_since_start() - started > limit)
                break;
        }
    }
    if (!done) {
        usbd_abort_pipe(pipe);
        *reason = "no_completion";
        return -1;
    }
    if (usbd_urb_status(urb, &status, &transferred) != EOK) {
        /* The r16 APIM run: an idle 500 ms USBMUX read (the iPhone was
         * waiting for us) completed and then gave no status. An IN read with
         * nothing received means "no data yet"; the values are logged once. */
        if (in) {
            static int idle_logged;

            if (!idle_logged) {
                idle_logged = 1;
                printf("usb_idle_read=no_status status=0x%08x transferred=%u\n",
                       (unsigned)status, (unsigned)transferred);
            }
            if (pipe == stats_pipe) {
                in_nostatus++;
                if (transferred > 0) {
                    in_nostatus_with_bytes++;
                    in_nostatus_bytes += transferred;
                    if (in_nostatus_events++ < 8)
                        printf("usb_in_nostatus_event=transferred:%u length:%u status:0x%08x\n",
                               (unsigned)transferred, length, (unsigned)status);
                    /* Revision 45: r44's car run showed these are real
                     * blocks (r43's failure was the iPhone's late link, not
                     * them). Kept through the partial-read checks. */
                    if (pipe == partial_pipe && transferred < length) {
                        in_partial_reads++;
                        in_partial_bytes += transferred;
                        partial_last = 1;
                        return (int)transferred;
                    }
                } else if (length >= 4 && memcmp(buffer, "NCMH", 4) == 0) {
                    int recovered;

                    in_header_unreported++;
                    recovered = pipe == partial_pipe ? header_block_length(buffer, length) : 0;
                    if (recovered > 0) {
                        in_header_recovered++;
                        in_partial_reads++;
                        in_partial_bytes += (unsigned long)recovered;
                        partial_last = 1;
                        return recovered;
                    }
                }
            }
            return 0;
        }
        *reason = "status_failed";
        return -1;
    }
    if ((status & USBD_URB_STATUS_MASK) == USBD_STATUS_CMP) {
        if (in && pipe == stats_pipe)
            in_complete++;
        return (int)transferred;
    }
    if (in && (status & USBD_URB_STATUS_MASK) == USBD_STATUS_TIMEOUT) {
        if (transferred == 0) {
            if (pipe == stats_pipe) {
                in_timeout_empty++;
                if (length >= 4 && memcmp(buffer, "NCMH", 4) == 0) {
                    int recovered;

                    in_header_unreported++;
                    recovered = pipe == partial_pipe ? header_block_length(buffer, length) : 0;
                    if (recovered > 0) {
                        in_header_recovered++;
                        in_partial_reads++;
                        in_partial_bytes += (unsigned long)recovered;
                        partial_last = 1;
                        return recovered;
                    }
                }
            }
            return 0;
        }
        if (pipe != partial_pipe) {
            in_partial_ignored++;
            return 0;
        }
        if (in_partial_reads + in_partial_full < 8)
            printf("usb_in_partial_event=transferred:%u length:%u status:0x%08x\n",
                   (unsigned)transferred, length, (unsigned)status);
        if (transferred >= length) {
            in_partial_full++; /* a whole buffer on a timeout: not believed */
            return 0;
        }
        in_partial_reads++;
        in_partial_bytes += transferred;
        partial_last = 1;
        return (int)transferred;
    }
    *reason = (status & USBD_USB_STATUS_MASK) == USBD_STATUS_STALL ? "stall" :
              (status & USBD_URB_STATUS_MASK) == USBD_STATUS_TIMEOUT ? "timeout" : "error";
    return -1;
}

/* One IN control transfer on the default pipe. Returns the byte count, or -1
 * and writes a short reason. */
static int bulk_transfer(struct usbd_pipe *pipe, struct usbd_urb *urb, int in,
                         unsigned char *buffer, unsigned length, unsigned timeout_ms,
                         const char **reason)
{
    return pipe_transfer(pipe, urb, in, 0, buffer, length, timeout_ms, reason);
}

static int control_in(struct usbd_pipe *pipe, struct usbd_urb *urb, unsigned char *buffer,
                      unsigned rtype, unsigned request, unsigned value, unsigned index,
                      unsigned length, const char **reason)
{
    _Uint32t status = 0;
    _Uint32t transferred = 0;
    int done = 0, waited;

    memset(buffer, 0, length);
    if (usbd_setup_vendor(urb, URB_DIR_IN | URB_SHORT_XFER_OK, (_Uint16t)request,
                          (_Uint16t)rtype, (_Uint16t)value, (_Uint16t)index,
                          buffer, length) != EOK) {
        *reason = "setup_failed";
        return -1;
    }
    pthread_mutex_lock(&lock);
    transfer_done = 0;
    pthread_mutex_unlock(&lock);
    if (usbd_io(urb, pipe, on_transfer, NULL, CONTROL_TIMEOUT_MS) != EOK) {
        *reason = "io_failed";
        return -1;
    }
    /* Accept either the completion callback or a URB status that has left
     * the in-progress state, and record which one arrived first. */
    for (waited = 0; waited <= TRANSFER_WAIT_MS; waited += POLL_INTERVAL_MS) {
        pthread_mutex_lock(&lock);
        done = transfer_done;
        pthread_mutex_unlock(&lock);
        if (done) {
            completion = "callback";
            break;
        }
        if (usbd_urb_status(urb, &status, &transferred) == EOK &&
            (status & USBD_URB_STATUS_MASK) != USBD_STATUS_INPROG) {
            done = 1;
            completion = "status_poll";
            break;
        }
        pause_ms(POLL_INTERVAL_MS);
    }
    if (!done) {
        usbd_abort_pipe(pipe);
        *reason = "no_completion";
        return -1;
    }
    if (usbd_urb_status(urb, &status, &transferred) != EOK) {
        *reason = "status_failed";
        return -1;
    }
    if ((status & USBD_URB_STATUS_MASK) != USBD_STATUS_CMP) {
        if ((status & USBD_USB_STATUS_MASK) == USBD_STATUS_STALL)
            *reason = "stall";
        else if ((status & USBD_URB_STATUS_MASK) == USBD_STATUS_TIMEOUT)
            *reason = "timeout";
        else
            *reason = "error";
        return -1;
    }
    return (int)transferred;
}

struct listing {
    int configurations;
    int usbmux;
    int ncm;
    int ethernet;
};

/* Print every configuration and interface alternate of an attached device. */
static void list_descriptors(struct usbd_device *device, const char *prefix, struct listing *seen)
{
    struct usbd_desc_node *node;
    usbd_device_descriptor_t *descriptor = usbd_device_descriptor(device, &node);
    int configuration, interface, alternate;

    memset(seen, 0, sizeof(*seen));
    if (descriptor == NULL) {
        printf("%s_device_descriptor=unavailable\n", prefix);
        return;
    }
    printf("%s_product=0x%04x\n", prefix, (unsigned)descriptor->idProduct);
    printf("%s_bcd_device=0x%04x\n", prefix, (unsigned)descriptor->bcdDevice);
    printf("%s_configurations=%u\n", prefix, (unsigned)descriptor->bNumConfigurations);
    for (configuration = 1; configuration <= MAX_CONFIGURATION_VALUE; configuration++) {
        usbd_configuration_descriptor_t *config =
            usbd_configuration_descriptor(device, (_Uint8t)configuration, &node);

        if (config == NULL)
            continue;
        seen->configurations++;
        printf("%s_configuration=%d interfaces=%u\n", prefix, configuration,
               (unsigned)config->bNumInterfaces);
        for (interface = 0; interface < MAX_INTERFACE_NUMBER; interface++) {
            for (alternate = 0; alternate < MAX_ALTERNATE_SETTING; alternate++) {
                usbd_interface_descriptor_t *iface = usbd_interface_descriptor(
                    device, (_Uint8t)configuration, (_Uint8t)interface, (_Uint8t)alternate, &node);
                unsigned c, s, p;

                if (iface == NULL)
                    break;
                c = iface->bInterfaceClass;
                s = iface->bInterfaceSubClass;
                p = iface->bInterfaceProtocol;
                printf("%s_interface=cfg%d/if%d/alt%d 0x%02x/0x%02x/0x%02x endpoints=%u\n",
                       prefix, configuration, interface, alternate, c, s, p,
                       (unsigned)iface->bNumEndpoints);
                if (c == 0xff && s == 0xfe && p == 0x02)
                    seen->usbmux = 1;
                if (c == 0x02 && s == 0x0d)
                    seen->ncm = 1;
                if (c == 0xff && s == 0xfd)
                    seen->ethernet = 1;
            }
        }
    }
}

struct control {
    struct usbd_pipe *pipe;
    struct usbd_urb *urb;
    unsigned char *buffer;
};

static int open_control(struct usbd_device *device, struct control *control)
{
    struct usbd_desc_node *node;
    usbd_descriptors_t *descriptor;
    int status;

    memset(control, 0, sizeof(*control));
    descriptor = usbd_parse_descriptors(device, NULL, USB_DESC_DEVICE, 0, &node);
    if (descriptor == NULL) {
        printf("control_pipe=no_descriptor\n");
        return -1;
    }
    status = usbd_open_pipe(device, descriptor, &control->pipe);
    if (status != EOK) {
        printf("control_pipe=open_failed errno=%d (%s)\n", status, strerror(status));
        return -1;
    }
    control->urb = usbd_alloc_urb(NULL);
    control->buffer = usbd_alloc(16);
    if (control->urb == NULL || control->buffer == NULL) {
        printf("control_pipe=allocation_failed\n");
        return -1;
    }
    printf("control_pipe=opened\n");
    return 0;
}

static void close_control(struct control *control)
{
    /* Close the pipe before freeing what it used (revision 24). */
    if (control->pipe != NULL)
        usbd_close_pipe(control->pipe);
    if (control->urb != NULL)
        usbd_free_urb(control->urb);
    if (control->buffer != NULL)
        usbd_free(control->buffer);
    memset(control, 0, sizeof(*control));
}

static void read_state(struct control *control)
{
    const char *reason = "";
    int count;

    count = control_in(control->pipe, control->urb, control->buffer,
                       USB_DIRECTION_HOST | USB_RECIPIENT_DEVICE, REQUEST_GET_CONFIGURATION,
                       0, 0, 1, &reason);
    if (count == 1)
        printf("active_configuration=%u\n", (unsigned)control->buffer[0]);
    else
        printf("active_configuration=unreadable reason=%s\n", count < 0 ? reason : "short");

    count = control_in(control->pipe, control->urb, control->buffer,
                       USB_DIRECTION_HOST | USB_TYPE_VENDOR | USB_RECIPIENT_DEVICE,
                       REQUEST_GET_USB_MODE, 0, 0, 4, &reason);
    if (count > 0) {
        int i;

        printf("usb_mode=");
        for (i = 0; i < count; i++)
            printf("%s%u", i ? ":" : "", (unsigned)control->buffer[i]);
        printf(" length=%d\n", count);
    } else {
        printf("usb_mode=unreadable reason=%s\n", count < 0 ? reason : "empty");
    }
    printf("control_completion=%s\n", completion);
}

static void print_instance(const char *label, const usbd_device_instance_t *instance,
                           const char *outcome)
{
    printf("%s_try=path%u/dev%u gen%u config=0x%x iface=0x%x alternate=0x%x status=%s\n",
           label, (unsigned)instance->path, (unsigned)instance->devno,
           (unsigned)instance->generation, (unsigned)instance->config,
           (unsigned)instance->iface, (unsigned)instance->alternate, outcome);
}

/* Poll every instance announced since `first` until one attaches or the
 * window closes. Any interface gives a device handle whose default pipe
 * reaches the device. Busy counts per instance show how long OEM drivers
 * held each interface. */
static int attach(struct usbd_connection *connection, unsigned first,
                  struct usbd_device **device, const char *label, int window_ms)
{
    static unsigned busy[MAX_INSTANCES];
    static int last_status[MAX_INSTANCES];
    unsigned i, count = first, passes = 0, removed;
    int elapsed, status = ENODEV;

    *device = NULL;
    memset(busy, 0, sizeof(busy));
    for (i = 0; i < MAX_INSTANCES; i++)
        last_status[i] = -1;
    for (elapsed = 0; elapsed <= window_ms; elapsed += ATTACH_POLL_MS) {
        pthread_mutex_lock(&lock);
        count = insertions < MAX_INSTANCES ? insertions : MAX_INSTANCES;
        removed = removals;
        pthread_mutex_unlock(&lock);
        passes++;
        {
            int caught;

            pthread_mutex_lock(&lock);
            caught = early_device != NULL;
            pthread_mutex_unlock(&lock);
            if (caught && (*device = take_early_device(label)) != NULL)
                return 0;
        }
        if (always_on && elapsed == 8000)
            monitor_state("replug_iphone");
        /* Progress every five seconds, synced, so an interrupted run still
         * shows how far the search got. */
        if (elapsed > 0 && elapsed % 5000 == 0) {
            printf("%s_progress t_ms=%ld passes=%u instances=%u removals=%u\n", label,
                   elapsed_since_start(), passes, count > first ? count - first : 0u, removed);
            checkpoint(NULL);
        }
        for (i = first; i < count; i++) {
            usbd_device_instance_t instance;

            pthread_mutex_lock(&lock);
            instance = instances[i];
            pthread_mutex_unlock(&lock);
            status = usbd_attach(connection, &instance, 0, device);
            if (status != last_status[i]) {
                /* Each change of an interface's attach outcome, with time. */
                printf("%s_state=gen%u config=0x%x iface=0x%x status=%s t_ms=%ld\n", label,
                       (unsigned)instance.generation, (unsigned)instance.config,
                       (unsigned)instance.iface, status == EOK ? "ok" : strerror(status),
                       elapsed_since_start());
                checkpoint(NULL);
                last_status[i] = status;
            }
            if (status == EOK) {
                print_instance(label, &instance, "ok");
                printf("%s_attach=ok pass=%u elapsed_ms=%d instances=%u\n", label, passes,
                       elapsed, count - first);
                return 0;
            }
            *device = NULL;
            busy[i]++;
        }
        pause_ms(ATTACH_POLL_MS);
    }
    for (i = first; i < count; i++) {
        char outcome[48];
        usbd_device_instance_t instance;

        pthread_mutex_lock(&lock);
        instance = instances[i];
        pthread_mutex_unlock(&lock);
        snprintf(outcome, sizeof(outcome), "busy_passes=%u", busy[i]);
        print_instance(label, &instance, outcome);
    }
    printf("%s_attach=failed errno=%d (%s) passes=%u window_ms=%d instances=%u\n", label,
           status, strerror(status), passes, window_ms, count > first ? count - first : 0u);
    return -1;
}

/* Select the iPhone's CarPlay configuration (6, else 5) through the attached
 * interface and report the USBMUX endpoints for the next step. This takes
 * the iPhone away from the OEM iPod session until it is unplugged. The
 * 2026-11-30 r7 run listed configurations 5 and 6 with USBMUX and NCM while
 * Ford kept configuration 2 active. */
static int usbmux_mode;
static int pause_hook_stopped;

/* Run the wrapper's OEM pause hook (SYNCPLAY_PAUSE_HOOK, owner-approved
 * takeover test). "stop" pauses Ford's USB launcher and iPod service right
 * before the configuration switch; "cont" resumes them. The hook prints its
 * own report lines. Only plain absolute paths are accepted. */
static void run_pause_hook(const char *action)
{
    const char *hook = getenv("SYNCPLAY_PAUSE_HOOK");
    char command[512];
    size_t i;
    int status;

    if (hook == NULL || hook[0] != '/' || strlen(hook) > 400)
        return;
    for (i = 0; hook[i] != '\0'; i++) {
        char c = hook[i];

        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '/' || c == '.' || c == '_' || c == '-')) {
            printf("oem_pause_hook=rejected_path\n");
            return;
        }
    }
    /* Revision 46: the hook's safety net can follow this process instead
     * of a fixed delay (always-on: Ford resumes when the probe is gone). */
    snprintf(command, sizeof(command), "SYNCPLAY_PAUSE_OWNER=%ld sh %s %s", (long)getpid(), hook,
             action);
    fflush(stdout);
    status = system(command);
    printf("oem_pause_hook=%s status=%d t_ms=%ld\n", action, status, elapsed_since_start());
    checkpoint(NULL);
    if (strcmp(action, "stop") == 0)
        pause_hook_stopped = 1;
    else
        pause_hook_stopped = 0;
}

static int selected_config;
static int usbmux_interface = -1;
static unsigned select_first_instance;
static unsigned select_first_removal;

static int select_carplay_configuration(struct usbd_device *device, struct control *control)
{
    struct usbd_desc_node *node;
    int target = usbd_configuration_descriptor(device, 6, &node) != NULL ? 6 : 5;
    int status, interface, endpoint, seen[256];
    unsigned i, first, announced = 0, in_target = 0;

    memset(seen, 0, sizeof(seen));
    checkpoint("selecting_configuration");
    pthread_mutex_lock(&lock);
    first = insertions;
    pthread_mutex_unlock(&lock);
    selected_config = target;
    select_first_instance = first;
    /* Find the USBMUX interface from the cached descriptors before the
     * switch, so its announcement can be attached immediately. */
    for (interface = 0; interface < MAX_INTERFACE_NUMBER && usbmux_interface < 0; interface++) {
        usbd_interface_descriptor_t *iface = usbd_interface_descriptor(
            device, (_Uint8t)target, (_Uint8t)interface, 0, &node);

        if (iface != NULL && iface->bInterfaceClass == 0xff &&
            iface->bInterfaceSubClass == 0xfe && iface->bInterfaceProtocol == 0x02)
            usbmux_interface = interface;
    }
    pthread_mutex_lock(&lock);
    select_first_removal = removals;
    if (usbmux_mode && usbmux_interface >= 0) {
        usbmux_target_config = target;
        usbmux_target_interface = usbmux_interface;
        usbmux_target_armed = 1;
    }
    pthread_mutex_unlock(&lock);
    if (usbmux_mode)
        run_pause_hook("stop");
    status = usbd_select_config(device, (_Uint8t)target);
    printf("select_configuration=%d status=%s errno=%d t_ms=%ld\n", target,
           status == EOK ? "ok" : strerror(status), status, elapsed_since_start());
    checkpoint(NULL);
    if (status != EOK) {
        printf("usb_probe_result=select_config_failed\n");
        return -1;
    }
    if (open_control(device, control) == 0)
        read_state(control);
    close_control(control);
    for (interface = 0; interface < MAX_INTERFACE_NUMBER; interface++) {
        usbd_interface_descriptor_t *iface = usbd_interface_descriptor(
            device, (_Uint8t)target, (_Uint8t)interface, 0, &node);

        if (iface == NULL || iface->bInterfaceClass != 0xff ||
            iface->bInterfaceSubClass != 0xfe || iface->bInterfaceProtocol != 0x02)
            continue;
        if (usbmux_interface < 0)
            usbmux_interface = interface;
        /* Whether the endpoint argument is an index or an address is not
         * documented in the header, so try both forms and report each once. */
        for (endpoint = 0; endpoint < 32; endpoint++) {
            _Uint8t which = (_Uint8t)(endpoint < 16 ? endpoint : (endpoint - 16) | 0x80);
            usbd_endpoint_descriptor_t *ep = usbd_endpoint_descriptor(
                device, (_Uint8t)target, (_Uint8t)interface, 0, which, &node);

            if (ep == NULL || seen[ep->bEndpointAddress])
                continue;
            seen[ep->bEndpointAddress] = 1;
            printf("usbmux_endpoint=cfg%d/if%d address=0x%02x attributes=0x%02x max_packet=%u\n",
                   target, interface, (unsigned)ep->bEndpointAddress,
                   (unsigned)ep->bmAttributes, (unsigned)ep->wMaxPacketSize);
        }
    }
    /* Revision 63: the r60 car run announced every configuration 6
     * interface within 35 ms of the switch, yet a fixed 1.5 s wait (kept
     * from the r10 diagnostics) followed. Wait until the announcement
     * callback has tried the USBMUX interface, then 150 ms for the rest of
     * the interfaces; 1.5 s at most, as before. */
    {
        long waited = 0, ready_at = -1;

        while (waited < 1500) {
            int tried;

            pthread_mutex_lock(&lock);
            tried = !usbmux_target_armed || usbmux_early_status != -1;
            pthread_mutex_unlock(&lock);
            if (tried && ready_at < 0)
                ready_at = waited;
            if (ready_at >= 0 && waited - ready_at >= 150)
                break;
            pause_ms(10);
            waited += 10;
        }
        printf("after_select_wait_ms=%ld\n", waited);
    }
    print_usb_events("after_select", first, select_first_removal);
    pthread_mutex_lock(&lock);
    for (i = first; i < insertions && i < MAX_INSTANCES; i++) {
        announced++;
        if (instances[i].config == (_Uint32t)target)
            in_target++;
    }
    pthread_mutex_unlock(&lock);
    printf("announced_after_select=%u in_target_configuration=%u\n", announced, in_target);
    if (!usbmux_mode)
        printf("usb_probe_result=select_config_completed\n");
    return 0;
}

/* ---- USBMUX and lockdown over the CarPlay configuration (revision 9) ----
 * After the configuration is selected, attach to its USBMUX interface, open
 * the bulk pipes, exchange the USBMUX version and setup frames, open TCP to
 * lockdownd (port 62078) and send QueryType and GetValue ProductVersion.
 * Neither request needs pairing, so the iPhone shows no prompt. */

enum {
    MUX_OUT_CAPACITY = 4096,
    MUX_IN_CAPACITY = 16384,
    /* Data per TCP segment, so a frame fits MUX_OUT_CAPACITY. */
    MUX_SEGMENT_DATA = 4000,
    /* The USBMUX bulk endpoints use 512-byte packets. */
    MUX_PACKET_SIZE = 512,
    TCP_IN_CAPACITY = 32768,
    STEP_TIMEOUT_MS = 5000
};

struct mux_session {
    struct usbd_pipe *out_pipe;
    struct usbd_pipe *in_pipe;
    struct usbd_urb *out_urb;
    struct usbd_urb *in_urb;
    unsigned char *out_buffer;
    unsigned char *in_buffer;
    uint8_t rx[32768];
    size_t rx_size;
    uint16_t tx_sequence;
    uint16_t acknowledgement;
};

static struct mux_session mux;
/* The handle the USBMUX pipes were opened through (revision 22 reopens). */
static struct usbd_device *mux_device;

/* One TCP connection carried by USBMUX. Since revision 15 the lockdown
 * session and a lockdown service are open at the same time, as in
 * DiPlay's LockdownCarKitClient, so each connection keeps its own state and
 * receive buffer and mux_pump hands every segment to its connection. */
enum { TCP_CLOSED, TCP_SYN_SENT, TCP_OPEN, TCP_PEER_CLOSED, TCP_RESET };

struct tcp_conn {
    const char *name;
    uint16_t local_port;
    uint16_t remote_port;
    uint32_t sequence;
    uint32_t acknowledgement;
    int state;
    uint8_t in[TCP_IN_CAPACITY];
    size_t in_size;
};

static struct tcp_conn lockdown_conn = { "lockdown", 0, 0, 0, 0, TCP_CLOSED, { 0 }, 0 };
static struct tcp_conn service_conn = { "service", 0, 0, 0, 0, TCP_CLOSED, { 0 }, 0 };
static struct tcp_conn check_conn = { "usbmux_check", 0, 0, 0, 0, TCP_CLOSED, { 0 }, 0 };
static uint16_t next_local_port;

static int mux_write(const uint8_t *bytes, size_t size)
{
    const char *reason = "";

    if (size > MUX_OUT_CAPACITY)
        return -1;
    memcpy(mux.out_buffer, bytes, size);
    if (bulk_transfer(mux.out_pipe, mux.out_urb, 0, mux.out_buffer, (unsigned)size, 2000,
                      &reason) != (int)size) {
        printf("usbmux_write=failed reason=%s\n", reason);
        return -1;
    }
    return 0;
}

static int mux_send_frame(uint32_t protocol, const uint8_t *payload, size_t size)
{
    uint8_t frame[MUX_OUT_CAPACITY];
    size_t length = syncplay_usbmux_encode_frame(protocol, mux.tx_sequence, mux.acknowledgement,
                                                 payload, size, frame, sizeof(frame));

    if (length == 0 || mux_write(frame, length) != 0)
        return -1;
    mux.tx_sequence++;
    return 0;
}

static int tcp_send(struct tcp_conn *conn, uint8_t flags, const uint8_t *data, size_t size)
{
    uint8_t segment_bytes[MUX_OUT_CAPACITY - SYNCPLAY_USBMUX_HEADER_BYTES];
    struct syncplay_tcp_segment segment;
    size_t length;

    segment.source_port = conn->local_port;
    segment.destination_port = conn->remote_port;
    segment.sequence = conn->sequence;
    segment.acknowledgement = conn->acknowledgement;
    segment.flags = flags;
    segment.data = data;
    segment.data_size = size;
    length = syncplay_tcp_encode(&segment, segment_bytes, sizeof(segment_bytes));
    if (length == 0 || mux_send_frame(SYNCPLAY_USBMUX_PROTOCOL_TCP, segment_bytes, length) != 0)
        return -1;
    conn->sequence += (uint32_t)size;
    return 0;
}

/* Send data in segments of at most MUX_SEGMENT_DATA bytes. A frame that
 * fills whole 512-byte packets would need a zero-length packet to end the
 * transfer, so such a segment is made one byte shorter. */
static int tcp_send_data(struct tcp_conn *conn, const uint8_t *data, size_t size)
{
    while (size > 0) {
        size_t chunk = size < MUX_SEGMENT_DATA ? size : MUX_SEGMENT_DATA;

        if ((SYNCPLAY_USBMUX_HEADER_BYTES + SYNCPLAY_USBMUX_TCP_HEADER_BYTES + chunk) %
                MUX_PACKET_SIZE == 0)
            chunk--;
        if (tcp_send(conn, SYNCPLAY_TCP_ACK, data, chunk) != 0)
            return -1;
        data += chunk;
        size -= chunk;
    }
    return 0;
}

/* Decode the next frame, reading the IN pipe until timeout_ms. On 1 the frame
 * points into mux.rx; call mux_consume afterwards. */
static int mux_next_frame(struct syncplay_usbmux_frame *frame, size_t *consumed, long timeout_ms)
{
    long deadline = elapsed_since_start() + timeout_ms;

    for (;;) {
        const char *reason = "";
        int decoded = syncplay_usbmux_decode_frame(mux.rx, mux.rx_size, sizeof(mux.rx),
                                                   frame, consumed);
        int count;

        if (decoded == 1) {
            if (frame->protocol != SYNCPLAY_USBMUX_PROTOCOL_VERSION)
                mux.acknowledgement = frame->sequence;
            return 1;
        }
        if (decoded < 0) {
            printf("usbmux_frame=invalid\n");
            return -1;
        }
        if (elapsed_since_start() >= deadline)
            return 0;
        /* Revision 50: each read waits only as long as the caller allows
         * (at least 10 ms, at most 500 ms). r49 always waited 500 ms, so
         * every answer to the iPhone left about 0.75 s late (iAP2
         * identification and MFi took 5 s, the network start more). */
        {
            long left = deadline - elapsed_since_start();
            unsigned wait = left < 10 ? 10u : left > 500 ? 500u : (unsigned)left;

            count = bulk_transfer(mux.in_pipe, mux.in_urb, 1, mux.in_buffer, MUX_IN_CAPACITY,
                                  wait, &reason);
        }
        if (count < 0) {
            printf("usbmux_read=failed reason=%s\n", reason);
            return -1;
        }
        if (count == 0) {
            pause_ms(10);
            continue;
        }
        if ((size_t)count > sizeof(mux.rx) - mux.rx_size) {
            printf("usbmux_read=overflow\n");
            return -1;
        }
        memcpy(mux.rx + mux.rx_size, mux.in_buffer, (size_t)count);
        mux.rx_size += (size_t)count;
    }
}

static void mux_consume(size_t consumed)
{
    memmove(mux.rx, mux.rx + consumed, mux.rx_size - consumed);
    mux.rx_size -= consumed;
}

static struct tcp_conn *conn_for(const struct syncplay_tcp_segment *segment)
{
    struct tcp_conn *candidates[3];
    size_t i;

    candidates[0] = &lockdown_conn;
    candidates[1] = &service_conn;
    candidates[2] = &check_conn;
    for (i = 0; i < 3; i++) {
        struct tcp_conn *conn = candidates[i];

        if (conn->state != TCP_CLOSED && segment->destination_port == conn->local_port &&
            segment->source_port == conn->remote_port)
            return conn;
    }
    return NULL;
}

/* Read one frame (waiting up to timeout_ms) and hand a TCP segment to its
 * connection: data is appended and acknowledged, SYN-ACK opens, RST and FIN
 * close. Returns 1 after a frame, 0 on timeout, -1 on a USB error. */
static int mux_pump(long timeout_ms)
{
    struct syncplay_usbmux_frame frame;
    struct syncplay_tcp_segment segment;
    struct tcp_conn *conn;
    size_t consumed;
    int next = mux_next_frame(&frame, &consumed, timeout_ms);

    if (next <= 0)
        return next;
    if (frame.protocol != SYNCPLAY_USBMUX_PROTOCOL_TCP ||
        syncplay_tcp_decode(frame.payload, frame.payload_size, &segment) != 0 ||
        (conn = conn_for(&segment)) == NULL) {
        mux_consume(consumed);
        return 1;
    }
    if (segment.flags & SYNCPLAY_TCP_RST) {
        conn->state = TCP_RESET;
    } else if (conn->state == TCP_SYN_SENT) {
        if ((segment.flags & (SYNCPLAY_TCP_SYN | SYNCPLAY_TCP_ACK)) ==
            (SYNCPLAY_TCP_SYN | SYNCPLAY_TCP_ACK)) {
            conn->sequence += 1;
            conn->acknowledgement = segment.sequence + 1;
            conn->state = TCP_OPEN;
            (void)tcp_send(conn, SYNCPLAY_TCP_ACK, NULL, 0);
        }
    } else if (conn->state == TCP_OPEN) {
        int acknowledge = 0;

        if (segment.data_size > 0) {
            if (segment.data_size > sizeof(conn->in) - conn->in_size) {
                printf("%s_receive=overflow\n", conn->name);
                mux_consume(consumed);
                return -1;
            }
            memcpy(conn->in + conn->in_size, segment.data, segment.data_size);
            conn->in_size += segment.data_size;
            conn->acknowledgement += (uint32_t)segment.data_size;
            acknowledge = 1;
        }
        if (segment.flags & SYNCPLAY_TCP_FIN) {
            conn->acknowledgement += 1;
            conn->state = TCP_PEER_CLOSED;
            acknowledge = 1;
        }
        if (acknowledge)
            (void)tcp_send(conn, SYNCPLAY_TCP_ACK, NULL, 0);
    }
    mux_consume(consumed);
    return 1;
}

/* Open a connection from the next local port. SYN uses sequence 0 and
 * consumes one. Prints <name>_connect=... on failure. */
static int tcp_connect(struct tcp_conn *conn, uint16_t port)
{
    long deadline = elapsed_since_start() + STEP_TIMEOUT_MS;

    conn->local_port = ++next_local_port;
    conn->remote_port = port;
    conn->sequence = 0;
    conn->acknowledgement = 0;
    conn->in_size = 0;
    conn->state = TCP_SYN_SENT;
    if (tcp_send(conn, SYNCPLAY_TCP_SYN, NULL, 0) != 0) {
        conn->state = TCP_CLOSED;
        return -1;
    }
    while (conn->state == TCP_SYN_SENT) {
        long left = deadline - elapsed_since_start();
        int pumped = left > 0 ? mux_pump(left) : 0;

        if (pumped <= 0) {
            printf("%s_connect=%s\n", conn->name, pumped == 0 ? "no_reply" : "failed");
            conn->state = TCP_CLOSED;
            return -1;
        }
    }
    if (conn->state != TCP_OPEN) {
        printf("%s_connect=refused\n", conn->name);
        conn->state = TCP_CLOSED;
        return -1;
    }
    return 0;
}

static void tcp_close(struct tcp_conn *conn)
{
    if (conn->state == TCP_OPEN || conn->state == TCP_PEER_CLOSED)
        (void)tcp_send(conn, SYNCPLAY_TCP_RST | SYNCPLAY_TCP_ACK, NULL, 0);
    conn->state = TCP_CLOSED;
    conn->in_size = 0;
}

/* Wait until the connection holds more than `have` received bytes. 1: data,
 * 0: timeout, -1: the connection ended or USB failed. */
static int tcp_wait_more(struct tcp_conn *conn, size_t have, long deadline)
{
    while (conn->in_size <= have) {
        long left = deadline - elapsed_since_start();
        int pumped;

        if (conn->state != TCP_OPEN)
            return -1;
        if (left <= 0)
            return 0;
        pumped = mux_pump(left);
        if (pumped < 0)
            return -1;
    }
    return 1;
}

static void tcp_take(struct tcp_conn *conn, size_t size)
{
    memmove(conn->in, conn->in + size, conn->in_size - size);
    conn->in_size -= size;
}

/* ---- TLS over a connection (revision 15) ---- */

static uint8_t tls_plain[TCP_IN_CAPACITY];
static size_t tls_plain_size;

static int tls_flush(struct tcp_conn *conn, struct syncplay_tls *tls)
{
    static uint8_t out[16384];
    size_t size;

    while ((size = syncplay_tls_take_output(tls, out, sizeof(out))) > 0) {
        if (tcp_send_data(conn, out, size) != 0)
            return -1;
    }
    return 0;
}

/* Hand received ciphertext to TLS. */
static int tls_feed_from(struct tcp_conn *conn, struct syncplay_tls *tls)
{
    int fed = syncplay_tls_feed(tls, conn->in, conn->in_size);

    conn->in_size = 0;
    return fed;
}

static int tls_handshake_on(struct tcp_conn *conn, struct syncplay_tls *tls)
{
    long deadline = elapsed_since_start() + STEP_TIMEOUT_MS;

    for (;;) {
        int result = syncplay_tls_handshake(tls);

        if (tls_flush(conn, tls) != 0)
            return -1;
        if (result != 0)
            return result == 1 ? 0 : -1;
        if (tcp_wait_more(conn, 0, deadline) <= 0 || tls_feed_from(conn, tls) != 0) {
            /* Let TLS record an alert that arrived just before the end. */
            if (conn->in_size > 0)
                (void)tls_feed_from(conn, tls);
            (void)syncplay_tls_handshake(tls);
            return -1;
        }
    }
}

/* Send one length-prefixed lockdown message on conn, in plaintext or
 * through tls, and collect the reply body. */
static int conn_exchange(struct tcp_conn *conn, struct syncplay_tls *tls, const uint8_t *message,
                         size_t length, const char *request, char *body, size_t capacity)
{
    long deadline = elapsed_since_start() + STEP_TIMEOUT_MS;

    if (length == 0)
        return -1;
    if (tls != NULL) {
        tls_plain_size = 0;
        if (syncplay_tls_write(tls, message, length) != 0 || tls_flush(conn, tls) != 0)
            return -1;
    } else if (tcp_send_data(conn, message, length) != 0) {
        return -1;
    }
    for (;;) {
        const uint8_t *reply = tls != NULL ? tls_plain : conn->in;
        size_t collected = tls != NULL ? tls_plain_size : conn->in_size;
        long size = syncplay_lockdown_message_size(reply, collected, TCP_IN_CAPACITY - 4);
        int waited;

        if (size < 0 || (size_t)size >= capacity) {
            printf("lockdown_reply=too_large request=%s\n", request);
            return -1;
        }
        if (size > 0) {
            memcpy(body, reply + 4, (size_t)size);
            body[size] = '\0';
            if (tls != NULL) {
                memmove(tls_plain, tls_plain + 4 + size, tls_plain_size - 4 - (size_t)size);
                tls_plain_size -= 4 + (size_t)size;
            } else {
                tcp_take(conn, 4 + (size_t)size);
            }
            return (int)size;
        }
        if (tls != NULL) {
            long read = syncplay_tls_read(tls, tls_plain + tls_plain_size,
                                          sizeof(tls_plain) - tls_plain_size);

            if (read > 0) {
                tls_plain_size += (size_t)read;
                continue;
            }
            if (read < 0 || tls_flush(conn, tls) != 0) {
                printf("lockdown_reply=tls_closed request=%s\n", request);
                return -1;
            }
        }
        /* Plaintext replies stay in conn->in until complete; TLS input was
         * already handed over, so wait for any new bytes. */
        waited = tcp_wait_more(conn, tls != NULL ? 0 : conn->in_size, deadline);
        if (waited <= 0) {
            printf("lockdown_reply=%s request=%s\n",
                   waited == 0 ? "timeout" : conn->state == TCP_RESET ? "reset" : "closed", request);
            return -1;
        }
        if (tls != NULL && tls_feed_from(conn, tls) != 0)
            return -1;
    }
}

static int lockdown_exchange(const uint8_t *message, size_t length, const char *request,
                             char *body, size_t capacity)
{
    return conn_exchange(&lockdown_conn, NULL, message, length, request, body, capacity);
}

static int lockdown_call(const char *request, const char *key, char *body, size_t capacity)
{
    uint8_t message[1024];
    size_t length = syncplay_lockdown_request("SyncPlay", request, key, message, sizeof(message));

    return lockdown_exchange(message, length, request, body, capacity);
}

static int lockdown_connect(void)
{
    return tcp_connect(&lockdown_conn, SYNCPLAY_USBMUX_LOCKDOWN_PORT);
}

static void lockdown_close(void)
{
    tcp_close(&lockdown_conn);
}

/* Keep only characters that cannot carry personal data or break the report. */
static void print_safe(const char *key, const char *value)
{
    char clean[64];
    size_t i, j = 0;

    for (i = 0; value[i] != '\0' && j + 1 < sizeof(clean); i++) {
        char c = value[i];

        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            c == '.' || c == '-' || c == '_')
            clean[j++] = c;
    }
    clean[j] = '\0';
    printf("%s=%s\n", key, j > 0 ? clean : "unknown");
}

/* Release the USBMUX pipes and buffers; the device handle stays attached. */
static void mux_release(void)
{
    /* Close the pipes first, so no completion arrives after a free. */
    if (mux.in_pipe != NULL) {
        usbd_abort_pipe(mux.in_pipe);
        usbd_close_pipe(mux.in_pipe);
    }
    if (mux.out_pipe != NULL) {
        usbd_abort_pipe(mux.out_pipe);
        usbd_close_pipe(mux.out_pipe);
    }
    if (mux.in_urb != NULL)
        usbd_free_urb(mux.in_urb);
    if (mux.out_urb != NULL)
        usbd_free_urb(mux.out_urb);
    if (mux.in_buffer != NULL)
        usbd_free(mux.in_buffer);
    if (mux.out_buffer != NULL)
        usbd_free(mux.out_buffer);
    memset(&mux, 0, sizeof(mux));
}

/* Open the USBMUX bulk pipes through a device handle. The route names the
 * handle in the report. Returns 0 with mux ready, or -1 after releasing. */
static int usbmux_open_pipes(struct usbd_device *device, const char *route)
{
    struct usbd_desc_node *node;
    usbd_endpoint_descriptor_t *in_endpoint = NULL, *out_endpoint = NULL;
    int endpoint, status;

    memset(&mux, 0, sizeof(mux));
    for (endpoint = 0; endpoint < 32; endpoint++) {
        _Uint8t which = (_Uint8t)(endpoint < 16 ? endpoint : (endpoint - 16) | 0x80);
        usbd_endpoint_descriptor_t *ep = usbd_endpoint_descriptor(
            device, (_Uint8t)selected_config, (_Uint8t)usbmux_interface, 0, which, &node);

        if (ep == NULL || (ep->bmAttributes & 0x03) != 0x02)
            continue;
        if ((ep->bEndpointAddress & 0x80) != 0 && in_endpoint == NULL)
            in_endpoint = ep;
        else if ((ep->bEndpointAddress & 0x80) == 0 && out_endpoint == NULL)
            out_endpoint = ep;
    }
    if (in_endpoint == NULL || out_endpoint == NULL) {
        printf("usbmux_pipes=no_endpoints route=%s\n", route);
        return -1;
    }
    status = usbd_open_pipe(device, (usbd_descriptors_t *)out_endpoint, &mux.out_pipe);
    if (status == EOK)
        status = usbd_open_pipe(device, (usbd_descriptors_t *)in_endpoint, &mux.in_pipe);
    if (status != EOK) {
        /* Some stacks need the interface setting selected before its pipes. */
        int selected = usbd_select_interface(device, (_Uint8t)usbmux_interface, 0);

        printf("usbmux_pipe_first_try=%s route=%s select_interface=%s\n", strerror(status),
               route, selected == EOK ? "ok" : strerror(selected));
        status = EOK;
        if (mux.out_pipe == NULL)
            status = usbd_open_pipe(device, (usbd_descriptors_t *)out_endpoint, &mux.out_pipe);
        if (status == EOK && mux.in_pipe == NULL)
            status = usbd_open_pipe(device, (usbd_descriptors_t *)in_endpoint, &mux.in_pipe);
    }
    if (status == EOK) {
        mux.out_urb = usbd_alloc_urb(NULL);
        mux.in_urb = usbd_alloc_urb(NULL);
        mux.out_buffer = usbd_alloc(MUX_OUT_CAPACITY);
        mux.in_buffer = usbd_alloc(MUX_IN_CAPACITY);
    }
    if (status != EOK || mux.out_pipe == NULL || mux.in_pipe == NULL || mux.out_urb == NULL ||
        mux.in_urb == NULL || mux.out_buffer == NULL || mux.in_buffer == NULL) {
        printf("usbmux_pipes=failed route=%s errno=%d (%s)\n", route, status, strerror(status));
        mux_release();
        return -1;
    }
    mux_device = device;
    printf("usbmux_pipes=opened route=%s out=0x%02x in=0x%02x t_ms=%ld\n", route,
           (unsigned)out_endpoint->bEndpointAddress, (unsigned)in_endpoint->bEndpointAddress,
           elapsed_since_start());
    checkpoint("usbmux_pipes");
    return 0;
}

/* ---- Lockdown pairing (revision 13) ----
 * The root and host keys are generated before the iPhone arrives. Then, on
 * the lockdown connection: SetValue UntrustedHostBUID, GetValue
 * DevicePublicKey and WiFiAddress, and Pair until the owner has tapped
 * Trust and entered the passcode. Each retry uses a new connection, as
 * DiPlay's LockdownPairingClient does. StartSession then shows that the
 * iPhone accepts the record. The record goes to $SYNCPLAY_PAIR_RECORD. */

enum {
    PAIR_RETRY_MS = 1000,
    PAIR_BODY_CAPACITY = 16384,
    PAIR_KEY_CAPACITY = 4096,
    PAIR_ESCROW_CAPACITY = 8192,
    PAIR_FILE_CAPACITY = 65536
};

static int pair_mode;
/* --lockdown-session (revision 15): pair if needed, then TLS and carkit. */
static int session_mode;
static char existing_root_certificate[PAIR_KEY_CAPACITY];
static char existing_root_key[PAIR_KEY_CAPACITY];
static struct syncplay_pair_keys *pair_keys;
static char pair_host_id[SYNCPLAY_PAIR_ID_SIZE];
static char pair_system_buid[SYNCPLAY_PAIR_ID_SIZE];
static char existing_host_id[SYNCPLAY_PAIR_ID_SIZE];
static char existing_system_buid[SYNCPLAY_PAIR_ID_SIZE];
static const char *pair_record_path;

/* An environment path must be plain and absolute, like the hook. */
static const char *plain_absolute_path(const char *variable)
{
    const char *path = getenv(variable);
    size_t i;

    if (path == NULL || path[0] != '/' || strlen(path) > 400)
        return NULL;
    for (i = 0; path[i] != '\0'; i++) {
        char c = path[i];

        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '/' || c == '.' || c == '_' || c == '-'))
            return NULL;
    }
    return path;
}

static const char *pair_record_location(void)
{
    return plain_absolute_path("SYNCPLAY_PAIR_RECORD");
}

/* Decode one PEM <data> entry of the saved record into a NUL-terminated
 * buffer. Nothing of it is printed. */
static int read_pem(const char *text, size_t size, const char *name, char *output,
                    size_t capacity)
{
    size_t length = 0;

    if (syncplay_plist_data(text, size, name, (uint8_t *)output, capacity - 1, &length) != 0 ||
        length == 0) {
        OPENSSL_cleanse(output, capacity);
        output[0] = '\0';
        return -1;
    }
    output[length] = '\0';
    return 0;
}

/* Read HostID and SystemBUID (and, in the session mode, the root
 * identity) from a record saved by an earlier run. */
static void load_existing_record(void)
{
    static char text[PAIR_FILE_CAPACITY];
    FILE *file;
    size_t size;

    existing_host_id[0] = '\0';
    existing_system_buid[0] = '\0';
    if (pair_record_path == NULL)
        return;
    file = fopen(pair_record_path, "rb");
    if (file == NULL) {
        printf("pair_record=none\n");
        return;
    }
    size = fread(text, 1, sizeof(text) - 1, file);
    fclose(file);
    text[size] = '\0';
    if (syncplay_plist_string(text, size, "HostID", existing_host_id,
                              sizeof(existing_host_id)) != 0 ||
        syncplay_plist_string(text, size, "SystemBUID", existing_system_buid,
                              sizeof(existing_system_buid)) != 0) {
        existing_host_id[0] = '\0';
        printf("pair_record=unreadable\n");
    } else if (session_mode &&
               (read_pem(text, size, "RootCertificate", existing_root_certificate,
                         sizeof(existing_root_certificate)) != 0 ||
                read_pem(text, size, "RootPrivateKey", existing_root_key,
                         sizeof(existing_root_key)) != 0)) {
        /* Without the root identity there can be no TLS: pair again. */
        existing_host_id[0] = '\0';
        printf("pair_record=unreadable\n");
    } else {
        printf("pair_record=found\n");
    }
    OPENSSL_cleanse(text, size);
}

static int generate_pair_keys(void);

/* Generate the host's keys and identifiers. Returns 0 or -1. */
static int prepare_pairing(void)
{
    const char *source = "none";

    pair_record_path = pair_record_location();
    printf("pair_record_path=%s\n", pair_record_path != NULL ? "set" : "missing");
    if (pair_record_path == NULL) {
        printf("usb_probe_result=pair_record_path_missing\n");
        return -1;
    }
    load_existing_record();
    if (syncplay_pair_random_ready(&source) != 0) {
        printf("pair_random=unavailable\nusb_probe_result=pair_random_unavailable\n");
        return -1;
    }
    printf("pair_random=ready source=%s\n", source);
    /* Revision 55: with a pair record the keys are not needed (they are
     * for a new pairing only); r54 made them on every start, 12.5 s each. */
    if (existing_host_id[0] != '\0') {
        printf("pair_keys=deferred\n");
        return 0;
    }
    return generate_pair_keys();
}

static int generate_pair_keys(void)
{
    long started_ms = elapsed_since_start();

    checkpoint("pair_keys_start");
    pair_keys = syncplay_pair_keys_generate();
    if (pair_keys == NULL || syncplay_pair_uuid(pair_host_id) != 0 ||
        syncplay_pair_uuid(pair_system_buid) != 0) {
        unsigned long code = 0;
        const char *stage = syncplay_pair_failure(&code);

        printf("pair_keys=failed stage=%s openssl_error=0x%08lx\n", stage, code);
        printf("usb_probe_result=pair_keys_failed\n");
        return -1;
    }
    printf("pair_keys=generated elapsed_ms=%ld\n", elapsed_since_start() - started_ms);
    checkpoint("pair_keys_ready");
    return 0;
}

/* Write the record next to the reports on the owner's drive, through a
 * temporary file. Nothing of it is printed. */
static int save_pair_record(const struct syncplay_pair_record *record,
                            const uint8_t *escrow_bag, size_t escrow_bag_size)
{
    static char text[PAIR_FILE_CAPACITY];
    char temporary[420];
    size_t size = syncplay_pair_record_plist(record, escrow_bag, escrow_bag_size, text,
                                             sizeof(text));
    FILE *file;
    int ok;

    if (size == 0)
        return -1;
    snprintf(temporary, sizeof(temporary), "%s.tmp", pair_record_path);
    file = fopen(temporary, "wb");
    ok = file != NULL && fwrite(text, 1, size, file) == size && fflush(file) == 0 &&
         fsync(fileno(file)) == 0;
    if (file != NULL && fclose(file) != 0)
        ok = 0;
    OPENSSL_cleanse(text, size);
    if (ok) {
        /* The drive is FAT: remove an older record before the rename. */
        (void)remove(pair_record_path);
        ok = rename(temporary, pair_record_path) == 0;
    }
    if (!ok)
        (void)remove(temporary);
    /* The wrapper runs sync after the probe, which also flushes the rename. */
    return ok ? 0 : -1;
}

/* StartSession with a HostID. 1: accepted (the connection now expects TLS
 * and is closed), 0: refused with an error, -1: no usable reply. */
static int lockdown_start_session(const char *host_id, const char *system_buid,
                                  const char *which)
{
    static char body[PAIR_BODY_CAPACITY];
    uint8_t message[2048];
    char error[64], session[80];
    size_t length = syncplay_lockdown_start_session("SyncPlay", host_id, system_buid, message,
                                                    sizeof(message));
    int size = lockdown_exchange(message, length, "StartSession", body, sizeof(body));
    int ssl;

    if (size < 0)
        return -1;
    if (syncplay_lockdown_error(body, (size_t)size, error, sizeof(error)) != 0) {
        printf("lockdown_session=refused record=%s\n", which);
        print_safe("lockdown_session_error", error);
        return 0;
    }
    if (syncplay_plist_string(body, (size_t)size, "SessionID", session, sizeof(session)) != 0) {
        printf("lockdown_session=no_session_id record=%s\n", which);
        return -1;
    }
    OPENSSL_cleanse(session, sizeof(session));
    ssl = syncplay_plist_bool(body, (size_t)size, "EnableSessionSSL");
    printf("lockdown_session=started record=%s ssl=%s t_ms=%ld\n", which,
           ssl == 1 ? "required" : ssl == 0 ? "not_required" : "unknown", elapsed_since_start());
    checkpoint("lockdown_session");
    /* The next bytes are a TLS handshake: lockdown_tls_session runs it in
     * the session mode, and the pairing mode closes here. */
    if (!session_mode || ssl != 1)
        lockdown_close();
    return ssl == 1 || !session_mode ? 1 : -1;
}

static int lockdown_set_untrusted_buid(void)
{
    static char body[PAIR_BODY_CAPACITY];
    uint8_t message[1024];
    char error[64];
    size_t length = syncplay_lockdown_set_value("SyncPlay", "UntrustedHostBUID", pair_system_buid,
                                                message, sizeof(message));
    int size = lockdown_exchange(message, length, "SetValue", body, sizeof(body));

    if (size < 0)
        return -1;
    if (syncplay_lockdown_error(body, (size_t)size, error, sizeof(error)) != 0) {
        /* DiPlay stops here; SyncPlay reports it and still tries to pair. */
        print_safe("lockdown_untrusted_buid_error", error);
    }
    return 0;
}

/* GetValue DevicePublicKey and WiFiAddress, then build the record. */
static int build_pair_record(struct syncplay_pair_record *record)
{
    static char body[PAIR_BODY_CAPACITY];
    static uint8_t device_key[PAIR_KEY_CAPACITY];
    char wifi[64];
    size_t key_size = 0;
    int size, built;

    size = lockdown_call("GetValue", "DevicePublicKey", body, sizeof(body));
    if (size < 0 || syncplay_plist_data(body, (size_t)size, "Value", device_key,
                                        sizeof(device_key), &key_size) != 0 || key_size == 0) {
        printf("device_public_key=unavailable\n");
        return -1;
    }
    printf("device_public_key=received bytes=%lu\n", (unsigned long)key_size);
    size = lockdown_call("GetValue", "WiFiAddress", body, sizeof(body));
    if (size < 0 || syncplay_plist_string(body, (size_t)size, "Value", wifi, sizeof(wifi)) != 0) {
        printf("wifi_address=unavailable\n");
        return -1;
    }
    printf("wifi_address=received\n");
    built = syncplay_pair_record_build(pair_keys, device_key, key_size, pair_host_id,
                                       pair_system_buid, wifi, record);
    OPENSSL_cleanse(wifi, sizeof(wifi));
    if (built == 0) {
        printf("pair_record=built\n");
    } else {
        unsigned long code = 0;
        const char *stage = syncplay_pair_failure(&code);

        printf("pair_record=build_failed\n");
        print_safe("pair_record_failed_stage", stage);
        printf("pair_record_openssl_error=0x%08lx\n", code);
    }
    return built;
}

/* ---- iAP2 over the carkit stream (revision 16) ----
 * The wired link as DiPlay opens it (Iap2LinkChannel.open, WIRED_LINK_CONFIG
 * at 32f00ff2): detect and SYN at once, window 4, zero retransmissions and
 * zero cumulative acknowledgements, control session 10 version 2, EA
 * session 11 and file transfer session 12. The probe records the peer's
 * link parameters and the identifiers of the first control messages the
 * iPhone sends, answers none of them (no identity yet) and resets the
 * link. */

static int iap2_mode;
static struct syncplay_iap2_link iap2;

enum {
    IAP2_MAX_RECORDED = 48,
    IAP2_LISTEN_MS = SYNCPLAY_IAP2_LISTEN_MS,
    IAP2_CONNECT_MS = 6000,
    IAP2_PENDING = 4,
    IAP2_PENDING_BYTES = 2048
};

/* Identification messages wait here for the probe loop, because the link
 * callback must not send on the same link. */
struct iap2_pending {
    size_t size;
    uint8_t bytes[IAP2_PENDING_BYTES];
};

struct iap2_capture {
    unsigned control_messages;
    unsigned other_packets;
    uint16_t ids[IAP2_MAX_RECORDED];
    uint16_t lengths[IAP2_MAX_RECORDED];
    long t_ms[IAP2_MAX_RECORDED];
    unsigned pending_count;
    unsigned pending_dropped;
    struct iap2_pending pending[IAP2_PENDING];
    int accepted_index; /* index of IdentificationAccepted in ids, or -1 */
};

static struct iap2_capture iap2_seen;

/* A control session payload starts with 0x4040, a 16-bit length and a
 * 16-bit message identifier. Only those numbers are kept, plus the
 * identification messages (0x1D00 to 0x1D03) for the probe to answer. */
static void on_iap2_packet(void *context, uint8_t session, const uint8_t *payload, size_t size)
{
    struct iap2_capture *seen = context;

    if (session != 10) {
        seen->other_packets++;
        return;
    }
    if (size >= 6 && payload[0] == 0x40 && payload[1] == 0x40 &&
        ((payload[4] == 0x1d && payload[5] <= 0x03) ||
         (payload[4] == 0xaa && payload[5] <= 0x05) ||
         (payload[4] == 0x43 && payload[5] == 0x00))) {
        if (seen->pending_count < IAP2_PENDING && size <= IAP2_PENDING_BYTES) {
            memcpy(seen->pending[seen->pending_count].bytes, payload, size);
            seen->pending[seen->pending_count].size = size;
            seen->pending_count++;
        } else {
            seen->pending_dropped++;
        }
    }
    if (seen->control_messages < IAP2_MAX_RECORDED) {
        unsigned i = seen->control_messages;

        if (size >= 6 && payload[0] == 0x40 && payload[1] == 0x40) {
            seen->lengths[i] = (uint16_t)((payload[2] << 8) | payload[3]);
            seen->ids[i] = (uint16_t)((payload[4] << 8) | payload[5]);
            if (seen->ids[i] == SYNCPLAY_IAP2_IDENTIFICATION_ACCEPTED && seen->accepted_index < 0)
                seen->accepted_index = (int)i;
        } else {
            seen->lengths[i] = (uint16_t)size;
            seen->ids[i] = 0xffff;
        }
        seen->t_ms[i] = elapsed_since_start();
    }
    seen->control_messages++;
}

static const char *iap2_failure_name(enum syncplay_iap2_link_failure failure)
{
    switch (failure) {
    case SYNCPLAY_IAP2_LINK_NO_FAILURE: return "none";
    case SYNCPLAY_IAP2_LINK_DETECT_MISMATCH: return "detect_mismatch";
    case SYNCPLAY_IAP2_LINK_DETECT_TIMEOUT: return "detect_timeout";
    case SYNCPLAY_IAP2_LINK_SYNC_TIMEOUT: return "sync_timeout";
    case SYNCPLAY_IAP2_LINK_SYNC_REJECTED: return "sync_rejected";
    case SYNCPLAY_IAP2_LINK_UNEXPECTED_SYNC: return "unexpected_sync";
    case SYNCPLAY_IAP2_LINK_PEER_RESET: return "peer_reset";
    case SYNCPLAY_IAP2_LINK_RETRANSMIT_LIMIT: return "retransmit_limit";
    case SYNCPLAY_IAP2_LINK_OUTPUT_OVERFLOW: return "output_overflow";
    }
    return "unknown";
}

static int iap2_flush(struct tcp_conn *conn, struct syncplay_tls *tls)
{
    static uint8_t out[SYNCPLAY_IAP2_LINK_OUTPUT_CAPACITY];
    size_t size = syncplay_iap2_link_take_output(&iap2, out, sizeof(out));

    if (size == 0)
        return 0;
    if (syncplay_tls_write(tls, out, size) != 0 || tls_flush(conn, tls) != 0)
        return -1;
    return 0;
}

static void print_iap2_peer(void)
{
    const struct syncplay_iap2_link_params *peer = &iap2.peer;
    char sessions[64];
    size_t i, used = 0;

    sessions[0] = '\0';
    for (i = 0; i < peer->session_count && used + 12 < sizeof(sessions); i++)
        used += (size_t)snprintf(sessions + used, sizeof(sessions) - used, "%s%u/%u/%u",
                                 i == 0 ? "" : ",", (unsigned)peer->sessions[i].id,
                                 (unsigned)peer->sessions[i].type,
                                 (unsigned)peer->sessions[i].version);
    printf("iap2_peer=window:%u max_packet:%u retransmit_ms:%u ack_ms:%u retransmissions:%u "
           "acks:%u sessions:%s\n",
           (unsigned)peer->max_outstanding, (unsigned)peer->max_packet_length,
           (unsigned)peer->retransmit_timeout_ms, (unsigned)peer->cumulative_ack_timeout_ms,
           (unsigned)peer->max_retransmissions, (unsigned)peer->max_cumulative_acks, sessions);
}

/* ---- Identification (revision 17) ----
 * The iPhone opens the wired link with StartIdentification (0x1D00, seen on
 * the APIM in r16). The probe answers with IdentificationInformation built
 * by core/iap2-control.c from generic SyncPlay strings, never the owner's
 * identity, and reports IdentificationAccepted or IdentificationRejected.
 * After a rejection that only lists unsupported messages it retries once
 * without them, as DiPlay's Iap2IdentificationClient does. It then records
 * the next control message (RequestAuthenticationCertificate, 0xAA00, is
 * expected) and stops: MFi authentication needs the owner's identity. */

static int identify;

static const struct syncplay_iap2_identity syncplay_identity = {
    "SyncPlay", "SyncPlay APIM", "SyncPlay", "SYNCPLAY-0001", "0.17", "1.0", "fr",
    "com.syncplay.apim",
    /* CarPlay's NCM function: interface 3 of configuration 6 on the APIM
     * (0x02/0x0d), as in DiPlay's wired configuration. */
    3
};

struct identification_state {
    unsigned sent;
    int accepted;
    int rejected;
    int finished;
    int next_message;
    size_t omitted_count;
    uint16_t omitted[SYNCPLAY_IAP2_MAX_REJECTED_IDS];
};

static struct identification_state ident;

static void print_id_list(const char *key, const uint16_t *ids, size_t count)
{
    size_t i;

    printf("%s=", key);
    for (i = 0; i < count; i++)
        printf("%s0x%04x", i == 0 ? "" : ",", (unsigned)ids[i]);
    printf("%s\n", count == 0 ? "none" : "");
}

static int send_identification(long now)
{
    static uint8_t message[2048];
    size_t size = syncplay_iap2_identification(&syncplay_identity, ident.omitted,
                                               ident.omitted_count, message, sizeof(message));

    if (size == 0 ||
        syncplay_iap2_link_send(&iap2, 10, message, size, (uint32_t)now) != SYNCPLAY_IAP2_LINK_OK) {
        printf("identification=send_failed\n");
        return -1;
    }
    ident.sent++;
    printf("identification=sent attempt=%u bytes=%lu omitted=%lu t_ms=%ld\n", ident.sent,
           (unsigned long)size, (unsigned long)ident.omitted_count, now);
    checkpoint("identification_sent");
    return 0;
}

/* ---- MFi authentication (revision 18) ----
 * DiPlay's Iap2MfiAuthenticationClient at 32f00ff2: RequestAuthentication-
 * Certificate (0xAA00) is answered with AuthenticationCertificate (0xAA01,
 * the whole PKCS#7 container in parameter 0) and RequestAuthentication-
 * ChallengeResponse (0xAA02) with AuthenticationResponse (0xAA03, the raw
 * 64-byte P-256 signature of the 32-byte challenge). The iPhone answers
 * AuthenticationSucceeded (0xAA05) or AuthenticationFailed (0xAA04). The
 * identity comes from the owner's drive ($SYNCPLAY_IDENTITY_DIR); its bytes
 * are never printed. After success the probe records what the iPhone sends
 * next for a few seconds, then resets the link. */

enum { MFI_AFTER_SUCCESS_MS = SYNCPLAY_MFI_AFTER_SUCCESS_MS };

static int authenticate;
static struct syncplay_auth_provider mfi_provider;
static int mfi_provider_ready;

struct mfi_state {
    int certificate_sent;
    int responses_sent;
    int succeeded;
    int failed;
};

static struct mfi_state mfi;

/* ---- Wired control bring-up (revision 19) ----
 * After AuthenticationSucceeded, DiPlay's Iap2WiredControlClient sends a
 * PowerSourceUpdate and five subscriptions, then answers CarPlayAvailability
 * (0x4300). The probe sends the same power update (1,000 mA announced, a
 * conservative value for the original hub) and subscriptions, decodes
 * 0x4300 (availability flags and the identifier length only) and records
 * every message ID for a while. It does not send CarPlayStartSession yet:
 * that needs the NCM network and an AirPlay listener (next revision). Update
 * contents such as track titles or call details are never printed. */

enum { CONTROL_LISTEN_MS = SYNCPLAY_CONTROL_LISTEN_MS, CONTROL_CURRENT_MA = 1000 };

static int control_mode;

struct control_state {
    int bring_up_sent;
    int availability_seen;
};

static struct control_state carplay_control;

static int send_control_bring_up(long now)
{
    uint8_t message[128];
    size_t size = syncplay_iap2_power_source_update(CONTROL_CURRENT_MA, 1, message, sizeof(message));
    unsigned i;

    if (size == 0 ||
        syncplay_iap2_link_send(&iap2, 10, message, size, (uint32_t)now) != SYNCPLAY_IAP2_LINK_OK) {
        printf("control_power=send_failed\n");
        return -1;
    }
    printf("control_power=sent current_ma=%d charging=1 t_ms=%ld\n", CONTROL_CURRENT_MA, now);
    for (i = 0; i < SYNCPLAY_IAP2_SUBSCRIPTION_COUNT; i++) {
        size = syncplay_iap2_subscription(i, message, sizeof(message));
        if (size == 0 ||
            syncplay_iap2_link_send(&iap2, 10, message, size, (uint32_t)now) != SYNCPLAY_IAP2_LINK_OK) {
            printf("control_subscriptions=send_failed index=%u\n", i);
            return -1;
        }
    }
    printf("control_subscriptions=sent count=%d ids=0x5000,0x5200,0xae00,0x4157,0x4154\n",
           SYNCPLAY_IAP2_SUBSCRIPTION_COUNT);
    carplay_control.bring_up_sent = 1;
    checkpoint("control_bring_up_sent");
    return 0;
}

static void report_availability(const struct syncplay_iap2_message *message, long now)
{
    struct syncplay_iap2_carplay_availability availability;

    if (syncplay_iap2_carplay_availability_parse(message, &availability) != 0) {
        printf("carplay_availability=unreadable\n");
        return;
    }
    carplay_control.availability_seen++;
    printf("carplay_availability=received wired:%d usb_identifier_bytes:%ld wireless:%d "
           "theme_assets:%d malformed:%d t_ms=%ld\n",
           availability.wired_present ? availability.wired_available : -1,
           availability.usb_identifier_length,
           availability.wireless_present ? availability.wireless_available : -1,
           availability.theme_present ? availability.theme_available : -1,
           availability.malformed, now);
    checkpoint("carplay_availability");
}

/* ---- The CarPlay USB network (revision 20) ----
 * DiPlay's wired path (NcmUsbBridge.kt, Ipv6NcmBridge.kt and
 * CarPlayRuntimeConfig.kt at 32f00ff2): claim the NCM control and data
 * interfaces of the CarPlay configuration (3 and 4 on the APIM), select
 * alternate 1 of the data interface, then send CarPlayStartSession with the
 * head unit's link-local address. The iPhone resolves that address over
 * NCM and opens TCP to the AirPlay port. The probe answers only neighbour
 * solicitations for its own address and otherwise just counts frames:
 * ethertypes, ICMPv6 types, TCP SYNs by port and UDP ports. It prints no
 * addresses, MACs or payloads. Revision 24 completes one TCP connection to
 * the AirPlay port and reports the shape of the first request (see the
 * airplay_ functions); there is no AirPlay receiver yet. */

enum {
    NCM_CONTROL_INTERFACE = 3,
    NCM_DATA_INTERFACE = 4,
    NCM_DATA_ALTERNATE = 1,
    NCM_IN_CAPACITY = 32768,
    NCM_OUT_CAPACITY = 2048,
    NCM_LISTEN_MS = SYNCPLAY_NCM_LISTEN_MS,
    AIRPLAY_AFTER_REQUEST_MS = 3000,
    NCM_READ_MS = 8, /* revision 39: 20 before; an empty read ends each drain */
    NCM_STATUS_INTERVAL_MS = 500,
    NCM_MAX_PORTS = 8,
    AIRPLAY_PORT = 7000,
    AIRPLAY_EVENT_PORT = 7010, /* revision 27: the session's event channel (TCP) */
    AIRPLAY_TIMING_PORT = 7011, /* and its timing exchange (UDP) */
    AIRPLAY_KEEPALIVE_PORT = 7012, /* offered only when SETUP asks for keepAliveLowPower */
    AIRPLAY_SCREEN_PORT = 7020 /* revision 28: the main screen stream (TCP) */
};

/* Revision 23: DiPlay (NcmUsbBridge.readNcmHostMac) uses the MAC in the
 * iMACAddress string of the iPhone's CDC Ethernet functional descriptor
 * (on the first NCM control interface) as the head unit's MAC and as the
 * 0x4301 device identifier, and 02:00:00:00:00:02 only as a fallback. */
static uint8_t ncm_host_mac[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x02 };
static int ncm_mac_from_iphone;

/* ---- Revision 23: the NCM function as the iPhone describes it ----
 * Read with standard GET_DESCRIPTOR requests while the control pipe still
 * works (before configuration 6 is selected): the configuration 6
 * descriptor, the names of interfaces 3 to 6, and the iMACAddress string of
 * the CDC Ethernet functional descriptor (subtype 0x0f) on the first NCM
 * control interface, as DiPlay's NcmFunctionDiscovery and readNcmHostMac
 * do. The MAC itself is never printed. */
enum { DESCRIPTOR_CAPACITY = 1024 };

static int get_descriptor(struct control *control, unsigned char *buffer, unsigned type,
                          unsigned index, unsigned language, unsigned length)
{
    const char *reason = "";

    return control_in(control->pipe, control->urb, buffer,
                      USB_DIRECTION_HOST | USB_RECIPIENT_DEVICE, REQUEST_GET_DESCRIPTOR,
                      (type << 8) | index, language, length, &reason);
}

/* A string descriptor as ASCII (other characters become '?'). */
static int get_string(struct control *control, unsigned char *buffer, unsigned index,
                      char *out, size_t capacity)
{
    int count, i;
    size_t j = 0;

    if (index == 0 || capacity == 0)
        return -1;
    count = get_descriptor(control, buffer, 0x03, index, 0x0409, 255);
    if (count < 2 || buffer[1] != 0x03)
        return -1;
    if (buffer[0] < count)
        count = buffer[0];
    for (i = 2; i + 1 < count && j + 1 < capacity; i += 2)
        out[j++] = (buffer[i + 1] == 0 && buffer[i] >= 0x20 && buffer[i] < 0x7f) ? (char)buffer[i]
                                                                                   : '?';
    out[j] = '\0';
    return 0;
}

/* Interface names: letters, digits, '.', '-', '_'; a space becomes '_'. */
static void print_name(const char *key, const char *value)
{
    char clean[48];
    size_t i, j = 0;

    for (i = 0; value[i] != '\0' && j + 1 < sizeof(clean); i++) {
        char c = value[i];

        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            c == '.' || c == '-' || c == '_')
            clean[j++] = c;
        else if (c == ' ')
            clean[j++] = '_';
    }
    clean[j] = '\0';
    printf("%s%s\n", key, j > 0 ? clean : "unnamed");
}

static int hex_value(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static void read_ncm_function(struct control *control)
{
    unsigned char *buffer = usbd_alloc(DESCRIPTOR_CAPACITY);
    unsigned name_index[8], mac_index = 0;
    int config_index, total = 0, i, current = -1, current_is_control = 0, first_control = -1;
    char text[64];

    memset(name_index, 0, sizeof(name_index));
    if (buffer == NULL) {
        printf("ncm_descriptor=allocation_failed\n");
        return;
    }
    for (config_index = 0; config_index < 8 && total == 0; config_index++) {
        int count = get_descriptor(control, buffer, 0x02, (unsigned)config_index, 0, 9);

        if (count < 9)
            break;
        if (buffer[5] == 6) {
            total = buffer[2] | (buffer[3] << 8);
            if (total > DESCRIPTOR_CAPACITY)
                total = DESCRIPTOR_CAPACITY;
            count = get_descriptor(control, buffer, 0x02, (unsigned)config_index, 0,
                                   (unsigned)total);
            total = count > 0 ? count : -1;
        }
    }
    if (total <= 0) {
        printf("ncm_descriptor=unreadable\n");
        usbd_free(buffer);
        return;
    }
    for (i = 0; i + 2 <= total && buffer[i] >= 2 && i + buffer[i] <= total; i += buffer[i]) {
        const unsigned char *d = buffer + i;

        if (d[1] == 0x04 && d[0] >= 9) {
            current = d[2];
            current_is_control = d[5] == 0x02 && d[6] == 0x0d;
            if (d[3] == 0 && current < 8)
                name_index[current] = d[8];
            if (current_is_control && first_control < 0)
                first_control = current;
        } else if (d[1] == 0x24 && d[0] >= 4 && d[2] == 0x0f && current_is_control &&
                   current == first_control) {
            mac_index = d[3];
        }
    }
    printf("ncm_descriptor=read bytes=%d first_control=if%d\n", total, first_control);
    for (i = 3; i <= 6; i++) {
        printf("ncm_interface=cfg6/if%d name=", i);
        if (name_index[i] != 0 && get_string(control, buffer, name_index[i], text, sizeof(text)) == 0)
            print_name("", text);
        else
            printf("none\n");
    }
    if (first_control != NCM_CONTROL_INTERFACE)
        printf("ncm_control_interface=unexpected\n");
    if (mac_index == 0) {
        printf("ncm_host_mac=fallback reason=no_imac\n");
    } else if (get_string(control, buffer, mac_index, text, sizeof(text)) != 0) {
        printf("ncm_host_mac=fallback reason=string_unreadable\n");
    } else {
        uint8_t mac[6];
        int digits = 0, high = -1;
        size_t k;

        for (k = 0; text[k] != '\0'; k++) {
            int v = hex_value(text[k]);

            if (v < 0)
                continue;
            if (digits >= 12) {
                digits++;
                break;
            }
            if (high < 0) {
                high = v;
            } else {
                mac[digits / 2] = (uint8_t)((high << 4) | v);
                high = -1;
            }
            digits++;
        }
        if (digits != 12) {
            printf("ncm_host_mac=fallback reason=bad_length\n");
        } else {
            memcpy(ncm_host_mac, mac, sizeof(mac));
            ncm_mac_from_iphone = 1;
            printf("ncm_host_mac=from_iphone locally_administered=%d multicast=%d\n",
                   (mac[0] & 0x02) != 0, (mac[0] & 0x01) != 0);
        }
    }
    usbd_free(buffer);
}
static const uint8_t ncm_host_address[16] = { 0xfe, 0x80, 0, 0, 0, 0, 0, 0,
                                              0, 0, 0, 0, 0, 0, 0, 2 };
static int ncm_mode;
static struct usbd_connection *usb_connection;

struct port_count {
    int port;
    unsigned count;
};

struct ncm_state {
    struct usbd_device *control_device;
    struct usbd_device *data_device;
    struct usbd_pipe *in_pipe;
    struct usbd_pipe *out_pipe;
    struct usbd_urb *in_urb;
    struct usbd_urb *out_urb;
    unsigned char *in_buffer;
    unsigned char *out_buffer;
    /* Revision 23: the control interface's interrupt IN (notifications). */
    struct usbd_pipe *status_pipe;
    struct usbd_urb *status_urb;
    unsigned char *status_buffer;
    long last_status_ms;
    unsigned notifications, status_reads;
    int active;
    int start_session_sent;
    uint16_t sequence;
    unsigned transfers, bad_blocks, frames, ipv6, other_ethertype, to_us;
    unsigned solicitations_for_us, advertisements_sent, advertisement_failures;
    unsigned icmpv6[256];
    struct port_count syn[NCM_MAX_PORTS];
    struct port_count udp[NCM_MAX_PORTS];
    unsigned tcp_other;
    long first_frame_ms, first_syn_ms;
    long late_connect_ms; /* revision 44 */
    int late_connect_extended;
    unsigned max_drained, loop_passes;
    long loop_last_ms, loop_max_ms;
    /* Revision 40: NTB16 blocks reassembled across reads (DiPlay's
     * NcmUsbBridge); r39 lost 36 blocks parsing each read as one block. */
    struct syncplay_ntb16_stream stream;
    /* Revision 42: partial reads kept, refused, and suspected of
     * damaging the stream; three suspects turn the feature off. */
    unsigned long partial_kept, partial_rejected;
    unsigned partial_suspect, partial_window;
    int partial_disabled;
    /* Revision 43: what came before each of the first resyncs (sizes and
     * counts only): empty reads since the last data, whether the read began
     * a block, whether it was a partial one, how full the stream was. */
    unsigned empty_run, resync_events;
    unsigned long full_reads;
    /* Revision 21: read timing, head-unit transmissions and the link. */
    unsigned polls, poll_data, poll_empty, poll_failed;
    long poll_max_ms, poll_total_ms;
    unsigned out_attempts, out_accepted, out_refused, announcement_rounds;
    long link_opened_ms, last_announcement_ms, start_session_ms;
    unsigned start_sessions, messages_at_start;
    /* Revision 22: USBMUX checks between the activation steps. */
    unsigned checks, checks_dead;
    int baseline_dead, late_check_done;
    const char *broken_step;
    const char *recovered_by;
};

static struct ncm_state ncm;

/* ---- Revision 22: does activating NCM stop USBMUX? ----
 * r20 and r21 lost all USBMUX traffic from the moment NCM was activated. A
 * check opens a new USBMUX connection to lockdownd and asks QueryType, a
 * request that needs no pairing and always gets an answer while USBMUX
 * works. iAP2 bytes that arrive meanwhile stay queued on the carkit
 * connection. */
static int usbmux_check(const char *step)
{
    uint8_t message[512];
    char body[1024];
    long started = elapsed_since_start();
    size_t length = syncplay_lockdown_request("SyncPlay", "QueryType", NULL, message,
                                              sizeof(message));
    int alive = tcp_connect(&check_conn, SYNCPLAY_USBMUX_LOCKDOWN_PORT) == 0 &&
                conn_exchange(&check_conn, NULL, message, length, "QueryType", body,
                              sizeof(body)) > 0 &&
                strstr(body, "com.apple.mobile.lockdown") != NULL;

    tcp_close(&check_conn);
    ncm.checks++;
    if (!alive)
        ncm.checks_dead++;
    printf("usbmux_check=%s step=%s ms=%ld carkit_pending_bytes=%lu t_ms=%ld\n",
           alive ? "alive" : "dead", step, elapsed_since_start() - started,
           (unsigned long)service_conn.in_size, elapsed_since_start());
    return alive;
}

static void count_port(struct port_count *ports, int port)
{
    size_t i;

    for (i = 0; i < NCM_MAX_PORTS; i++) {
        if (ports[i].count != 0 && ports[i].port == port) {
            ports[i].count++;
            return;
        }
        if (ports[i].count == 0) {
            ports[i].port = port;
            ports[i].count = 1;
            return;
        }
    }
}

/* Find an announced instance of the selected configuration. */
static int find_instance(unsigned interface, usbd_device_instance_t *found)
{
    unsigned i, count;
    int ok = 0;

    pthread_mutex_lock(&lock);
    count = insertions < MAX_INSTANCES ? insertions : MAX_INSTANCES;
    for (i = select_first_instance; i < count && !ok; i++) {
        if (instances[i].config == (_Uint32t)selected_config && instances[i].iface == interface) {
            *found = instances[i];
            ok = 1;
        }
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

/* Revision 23: open the NCM control interface's interrupt IN endpoint,
 * which DiPlay polls for CDC notifications. Failure is reported only. */
static void ncm_open_status(void)
{
    usbd_endpoint_descriptor_t *found = NULL;
    struct usbd_desc_node *node;
    int endpoint, status;

    for (endpoint = 16; endpoint < 32 && found == NULL; endpoint++) {
        usbd_endpoint_descriptor_t *ep = usbd_endpoint_descriptor(
            ncm.control_device, (_Uint8t)selected_config, NCM_CONTROL_INTERFACE, 0,
            (_Uint8t)((endpoint - 16) | 0x80), &node);

        if (ep != NULL && (ep->bmAttributes & 0x03) == 0x03)
            found = ep;
    }
    if (found == NULL) {
        printf("ncm_status_endpoint=none\n");
        return;
    }
    status = usbd_open_pipe(ncm.control_device, (usbd_descriptors_t *)found, &ncm.status_pipe);
    ncm.status_urb = usbd_alloc_urb(NULL);
    ncm.status_buffer = usbd_alloc(64);
    if (status != EOK || ncm.status_urb == NULL || ncm.status_buffer == NULL) {
        printf("ncm_status_endpoint=0x%02x open_failed errno=%d\n",
               (unsigned)found->bEndpointAddress, status);
        if (status == EOK)
            usbd_close_pipe(ncm.status_pipe);
        ncm.status_pipe = NULL;
        return;
    }
    printf("ncm_status_endpoint=0x%02x\n", (unsigned)found->bEndpointAddress);
}

/* Read one CDC notification (20 ms) at most every 500 ms. Only the
 * notification code and value are printed, for the first six. */
static void ncm_poll_status(void)
{
    const char *reason = "";
    long now = elapsed_since_start();
    int count;

    if (ncm.status_pipe == NULL || now - ncm.last_status_ms < NCM_STATUS_INTERVAL_MS)
        return;
    ncm.last_status_ms = now;
    ncm.status_reads++;
    count = pipe_transfer(ncm.status_pipe, ncm.status_urb, 1, 1, ncm.status_buffer, 64, 20,
                          &reason);
    if (count >= 8) {
        unsigned value = (unsigned)(ncm.status_buffer[2] | (ncm.status_buffer[3] << 8));

        if (ncm.notifications++ < 6)
            printf("ncm_notification=code:0x%02x value:%u t_ms=%ld\n",
                   (unsigned)ncm.status_buffer[1], value, now);
        /* Revision 44: r43's iPhone reported its network connected 16 s
         * after the start (r42's 1.5 s), when the ten announcement rounds
         * were spent and 4 s of listening were left. A late "connected"
         * starts the announcements and the listening over. */
        if (ncm.status_buffer[1] == 0x00 && value == 1 && ncm.link_opened_ms == 0 &&
            ncm.start_sessions > 0 && ncm.late_connect_ms == 0) {
            ncm.late_connect_ms = now;
            if (ncm.announcement_rounds >= 3) {
                ncm.announcement_rounds = 0;
                ncm.last_announcement_ms = 0;
                printf("ncm_late_connect=announcing_again t_ms=%ld\n", now);
            }
        }
    } else if (count < 0 && ncm.status_reads == 1) {
        printf("ncm_status_read=failed reason=%s\n", reason);
    }
}

/* Stop the activation when a check after a step finds USBMUX dead. */
#define NCM_STEP(name)                                                     \
    do {                                                                   \
        if (check != NULL && !check(name)) {                               \
            ncm.broken_step = (name);                                      \
            printf("ncm=stopped_after step=%s\n", (name));                 \
            return -1;                                                     \
        }                                                                  \
    } while (0)

/* Activate NCM. With check (revision 22) USBMUX is tested after each step:
 * attach the data interface, attach the control interface, select the
 * alternate setting, open the bulk pipes. */
static int ncm_activate(int (*check)(const char *step))
{
    usbd_device_instance_t instance;
    usbd_endpoint_descriptor_t *in_endpoint = NULL, *out_endpoint = NULL;
    struct usbd_desc_node *node;
    int status, endpoint, selected;

    if (usb_connection == NULL || !find_instance(NCM_DATA_INTERFACE, &instance)) {
        printf("ncm=data_interface_not_announced\n");
        return -1;
    }
    status = usbd_attach(usb_connection, &instance, 0, &ncm.data_device);
    if (status != EOK) {
        printf("ncm=data_attach_failed errno=%d (%s)\n", status, strerror(status));
        ncm.data_device = NULL;
        return -1;
    }
    NCM_STEP("attach_data");
    /* Claim the control interface too, as DiPlay does; no class request
     * is sent. Its failure is reported but not fatal. */
    if (find_instance(NCM_CONTROL_INTERFACE, &instance)) {
        status = usbd_attach(usb_connection, &instance, 0, &ncm.control_device);
        if (status != EOK)
            ncm.control_device = NULL;
        printf("ncm_control_attach=%s\n", status == EOK ? "ok" : strerror(status));
        if (status == EOK)
            ncm_open_status();
    } else {
        printf("ncm_control_attach=not_announced\n");
    }
    NCM_STEP("attach_control");
    selected = usbd_select_interface(ncm.data_device, NCM_DATA_INTERFACE, NCM_DATA_ALTERNATE);
    printf("ncm_select_alternate=%s\n", selected == EOK ? "ok" : strerror(selected));
    NCM_STEP("select_alternate");
    for (endpoint = 0; endpoint < 32; endpoint++) {
        _Uint8t which = (_Uint8t)(endpoint < 16 ? endpoint : (endpoint - 16) | 0x80);
        usbd_endpoint_descriptor_t *ep = usbd_endpoint_descriptor(
            ncm.data_device, (_Uint8t)selected_config, NCM_DATA_INTERFACE, NCM_DATA_ALTERNATE,
            which, &node);

        if (ep == NULL || (ep->bmAttributes & 0x03) != 0x02)
            continue;
        if ((ep->bEndpointAddress & 0x80) != 0 && in_endpoint == NULL)
            in_endpoint = ep;
        else if ((ep->bEndpointAddress & 0x80) == 0 && out_endpoint == NULL)
            out_endpoint = ep;
    }
    if (in_endpoint == NULL || out_endpoint == NULL) {
        printf("ncm=no_bulk_endpoints\n");
        return -1;
    }
    status = usbd_open_pipe(ncm.data_device, (usbd_descriptors_t *)in_endpoint, &ncm.in_pipe);
    if (status == EOK)
        status = usbd_open_pipe(ncm.data_device, (usbd_descriptors_t *)out_endpoint, &ncm.out_pipe);
    ncm.in_urb = usbd_alloc_urb(NULL);
    ncm.out_urb = usbd_alloc_urb(NULL);
    ncm.in_buffer = usbd_alloc(NCM_IN_CAPACITY);
    ncm.out_buffer = usbd_alloc(NCM_OUT_CAPACITY);
    if (status != EOK || ncm.in_urb == NULL || ncm.out_urb == NULL || ncm.in_buffer == NULL ||
        ncm.out_buffer == NULL) {
        printf("ncm=pipes_failed errno=%d (%s)\n", status, strerror(status));
        return -1;
    }
    ncm.active = 1;
    printf("ncm=active data=cfg%d/if%d/alt%d in=0x%02x out=0x%02x max_packet=%u t_ms=%ld\n",
           selected_config, NCM_DATA_INTERFACE, NCM_DATA_ALTERNATE,
           (unsigned)in_endpoint->bEndpointAddress, (unsigned)out_endpoint->bEndpointAddress,
           (unsigned)out_endpoint->wMaxPacketSize, elapsed_since_start());
    checkpoint("ncm_active");
    NCM_STEP("open_pipes");
    return 0;
}
#undef NCM_STEP

/* Stop and close a pipe before its URB and buffer are freed, so no late
 * completion can write into freed memory. */
static void release_pipe(struct usbd_pipe **pipe, struct usbd_urb **urb, unsigned char **buffer)
{
    if (*pipe != NULL) {
        usbd_abort_pipe(*pipe);
        usbd_close_pipe(*pipe);
    }
    if (*urb != NULL)
        usbd_free_urb(*urb);
    if (*buffer != NULL)
        usbd_free(*buffer);
    *pipe = NULL;
    *urb = NULL;
    *buffer = NULL;
}

/* The r23 APIM run crashed here (SIGSEGV in the allocator): the status
 * pipe was closed after its control interface had been detached. Every
 * pipe is now closed before any detach. */
static void ncm_release(void)
{
    release_pipe(&ncm.status_pipe, &ncm.status_urb, &ncm.status_buffer);
    release_pipe(&ncm.in_pipe, &ncm.in_urb, &ncm.in_buffer);
    release_pipe(&ncm.out_pipe, &ncm.out_urb, &ncm.out_buffer);
    if (ncm.data_device != NULL)
        usbd_detach(ncm.data_device);
    if (ncm.control_device != NULL)
        usbd_detach(ncm.control_device);
    ncm.status_buffer = NULL;
    ncm.status_urb = NULL;
    ncm.status_pipe = NULL;
    ncm.in_buffer = ncm.out_buffer = NULL;
    ncm.in_urb = ncm.out_urb = NULL;
    ncm.in_pipe = ncm.out_pipe = NULL;
    ncm.data_device = ncm.control_device = NULL;
    ncm.active = 0;
}

/* Send one Ethernet frame. Returns 1 when the iPhone accepted it. The first
 * accepted frame opens the link (DiPlay NcmUsbBridge: before that the
 * iPhone NAKs the path, so the write is kept short). */
static int ncm_transmit(const uint8_t *frame, size_t size)
{
    uint8_t block[NCM_OUT_CAPACITY];
    const char *reason = "";
    size_t length = syncplay_ntb16_build(frame, size, ncm.sequence++, 512, block, sizeof(block));

    if (length == 0 || !ncm.active)
        return 0;
    ncm.out_attempts++;
    memcpy(ncm.out_buffer, block, length);
    if (bulk_transfer(ncm.out_pipe, ncm.out_urb, 0, ncm.out_buffer, (unsigned)length,
                      ncm.link_opened_ms != 0 ? 1000 : 20, &reason) != (int)length) {
        ncm.out_refused++;
        return 0;
    }
    ncm.out_accepted++;
    if (ncm.link_opened_ms == 0) {
        ncm.link_opened_ms = elapsed_since_start();
        printf("ncm_link=opened first_accepted_out t_ms=%ld\n", ncm.link_opened_ms);
        checkpoint("ncm_link_opened");
    }
    return 1;
}

static void ncm_send_frame(const uint8_t *frame, size_t size)
{
    if (ncm_transmit(frame, size))
        ncm.advertisements_sent++;
    else
        ncm.advertisement_failures++;
}

/* The head unit's own IPv6 announcements, once a second until the iPhone
 * accepts one (at most ten rounds). */
static void ncm_announce(long now)
{
    static const enum syncplay_ncm_announcement kinds[3] = {
        SYNCPLAY_NCM_DAD_SOLICITATION, SYNCPLAY_NCM_UNSOLICITED_ADVERTISEMENT,
        SYNCPLAY_NCM_ROUTER_SOLICITATION
    };
    uint8_t frame[128];
    size_t i, size;

    /* The 0x4301 leaves at the end of the loop pass that queued it: wait
     * 100 ms so the first round does not race it. */
    if (!ncm.active || ncm.start_sessions == 0 || ncm.link_opened_ms != 0 ||
        ncm.announcement_rounds >= 10 || now - ncm.start_session_ms < 100 ||
        (ncm.last_announcement_ms != 0 && now - ncm.last_announcement_ms < 1000))
        return;
    ncm.announcement_rounds++;
    ncm.last_announcement_ms = now;
    for (i = 0; i < 3; i++) {
        size = syncplay_ncm_announcement(kinds[i], ncm_host_address, ncm_host_mac, frame,
                                         sizeof(frame));
        if (size > 0)
            (void)ncm_transmit(frame, size);
    }
}

/* ---- Revisions 24 to 26: the head unit's AirPlay endpoint on NCM ----
 * r24 completed one TCP connection to fe80::2 port 7000 and the iPhone sent
 * POST /pair-setup. Revision 25 answers AirPlay pairing as DiPlay does
 * (core/airplay-pairing.c): pair-setup M1 to M6 and pair-verify M1 to M4
 * over RTSP, with the accessory's persistent Ed25519 identity, then turns
 * the connection into the encrypted control channel. Revision 26 answers
 * the first encrypted requests (core/airplay-receiver.c): POST /auth-setup
 * with the owner's MFi identity and GET /info with the display, then
 * reports the next ones (SETUP) by shape and plist key names without
 * answering them.
 * TCP: SYN-ACK with MSS 1440, in-order data only, an ACK for every data
 * segment, our data in segments of at most 1200 bytes, resent after 400 ms
 * until acknowledged (at most 8 times). Nothing identifying is printed:
 * request shapes only (method, path without query, header names). */
enum {
    AIRPLAY_RX_CAPACITY = 8192,
    AIRPLAY_TX_CAPACITY = 16384,
    AIRPLAY_MSS = 1440,
    AIRPLAY_SEGMENT = 1200,
    AIRPLAY_WINDOW = 65535,
    AIRPLAY_RESEND_MS = 400,
    AIRPLAY_MAX_RESENDS = 8,
    AIRPLAY_MAX_REPORTED = 8,
    AIRPLAY_PAIRING_LISTEN_MS = 10000,
    AIRPLAY_SESSION_LISTEN_MS = 15000,
    AIRPLAY_TIMING_INTERVAL_MS = 1000,
    AIRPLAY_SCREEN_IDLE_MS = 5000,
    AIRPLAY_SCREEN_BODY = 1048576,
    AIRPLAY_VIDEO_MAX_BYTES = 8388608,
    AIRPLAY_VIDEO_MAX_SAMPLES = 1500,
    AIRPLAY_TIMING_MAX_REQUESTS = 60
};

struct airplay_peer {
    uint8_t mac[6], ip[16];
    uint16_t port;
    uint32_t next; /* what we acknowledge */
};

struct airplay_conn {
    int state; /* 0 none, 1 SYN-ACK sent, 2 established, 3 closed */
    struct airplay_peer peer;
    uint32_t our_next, our_una;
    uint8_t rx[AIRPLAY_RX_CAPACITY]; /* RTSP plaintext */
    size_t rx_size;
    uint8_t crx[AIRPLAY_RX_CAPACITY]; /* ciphertext short of a whole frame */
    size_t crx_size;
    uint8_t tx[AIRPLAY_TX_CAPACITY]; /* sent, from our_una, not yet acknowledged */
    size_t tx_size;
    long tx_sent_ms;
    unsigned tx_resends;
    int encrypted;
    struct syncplay_control_cipher cipher;
    uint16_t port; /* ours */
    const char *name; /* the report prefix of its TCP lines */
    unsigned requests, responses, unanswered, encrypted_requests, reported;
    unsigned syns, syn_acks, acks_sent, data_segments, out_of_order, resets, refused;
    unsigned send_failures, resent, bad_messages, decrypt_failures;
    unsigned auth_setups, auth_setup_failures, infos, setups;
    unsigned session_setups, stream_setups, other_answered;
    long established_ms, finished_ms, extend_until;
    unsigned long bytes_in, bytes_out;
};

static struct airplay_conn airplay = { .port = AIRPLAY_PORT, .name = "airplay_tcp" };
static struct airplay_conn airplay_event = { .port = AIRPLAY_EVENT_PORT,
                                             .name = "airplay_event_tcp" };
static struct airplay_conn airplay_screen = { .port = AIRPLAY_SCREEN_PORT,
                                              .name = "airplay_screen_tcp" };
static void screen_connected(long now);
static void screen_receive(const uint8_t *data, size_t size, long now);

/* Revision 28: the screen stream and its recording. The MP4 goes to RAM
 * (/fs/tmpfs) for the SyncPlay - Video CarPlay app to replay; it is never
 * written to the drive, and a restart erases it. */
#ifndef SYNCPLAY_VIDEO_PATH
#define SYNCPLAY_VIDEO_PATH "/fs/tmpfs/syncplay-carplay.mp4"
#endif
#ifndef SYNCPLAY_VIDEO_INFO_PATH
#define SYNCPLAY_VIDEO_INFO_PATH "/fs/tmpfs/syncplay-carplay-info.txt"
#endif
#ifndef SYNCPLAY_VIDEO_SECONDS
#define SYNCPLAY_VIDEO_SECONDS 20
#endif
/* Revisions 29 and 30: how long the live screen and touch stay open after
 * the first picture. About 30 to 36 s pass before it, and the watchdog is
 * 170 s. */
#ifndef SYNCPLAY_LIVE_SECONDS
#define SYNCPLAY_LIVE_SECONDS 115
#endif
static struct {
    int set_up, connected, config_seen, config_ok, recording, recorded, failed_reported;
    struct syncplay_screen_reader reader;
    struct syncplay_h264_config config;
    uint8_t avcc[512];
    struct syncplay_mp4 mp4;
    unsigned long frames, idr, bytes, max_frame, bad_frames;
    uint64_t first_ns, last_ns;
    long first_ms, last_ms;
    const char *record_result;
} airplay_video;
static uint8_t airplay_screen_body[AIRPLAY_SCREEN_BODY];
static uint32_t airplay_video_sizes[AIRPLAY_VIDEO_MAX_SAMPLES];
static uint64_t airplay_video_times[AIRPLAY_VIDEO_MAX_SAMPLES];
static uint8_t airplay_video_sync[AIRPLAY_VIDEO_MAX_SAMPLES];
struct airplay_request;
static void event_handle(struct airplay_request *r, long now);

/* Revision 27: the timing exchange with the iPhone (DiPlay NtpClock). */
static struct {
    uint16_t peer_port; /* the iPhone's timingPort from SETUP */
    long next_request_ms;
    uint64_t pending; /* our last request's transmit time */
    unsigned sent, responses, peer_requests, answered, bad, keep_alive;
    int64_t rtt_min_us, rtt_max_us, offset_us;
} airplay_timing;
static void event_connected(long now);
static void airplay_close(struct airplay_conn *c);
static struct syncplay_airplay_identity airplay_identity;
static struct syncplay_pairing airplay_pairing;
static int airplay_identity_ready;
static enum syncplay_pairing_event airplay_last_event = SYNCPLAY_PAIRING_NONE;
static char airplay_identity_path[420];

static int airplay_random(uint8_t *out, size_t size)
{
    return RAND_bytes(out, (int)size) == 1 ? 0 : -1;
}

/* The identity lives next to the lockdown pair record on the owner's drive
 * (SyncPlayPair/airplay-accessory.bin), so the iPhone can pair-verify on
 * later runs. The seed is secret and never printed. */
static int airplay_identity_store(void)
{
    uint8_t data[1024];
    char temporary[440];
    size_t size = syncplay_airplay_identity_save(&airplay_identity, data, sizeof(data));
    FILE *file;
    int ok;

    if (size == 0 || airplay_identity_path[0] == '\0')
        return -1;
    snprintf(temporary, sizeof(temporary), "%s.tmp", airplay_identity_path);
    file = fopen(temporary, "wb");
    ok = file != NULL && fwrite(data, 1, size, file) == size && fflush(file) == 0 &&
         fsync(fileno(file)) == 0;
    if (file != NULL && fclose(file) != 0)
        ok = 0;
    OPENSSL_cleanse(data, sizeof(data));
    if (ok) {
        (void)remove(airplay_identity_path);
        ok = rename(temporary, airplay_identity_path) == 0;
    }
    if (!ok)
        (void)remove(temporary);
    return ok ? 0 : -1;
}

static size_t unhex(uint8_t *out, const char *text)
{
    size_t n = 0;

    for (; text[0] != '\0' && text[1] != '\0'; text += 2) {
        int hi = text[0] <= '9' ? text[0] - '0' : text[0] - 'a' + 10;
        int lo = text[1] <= '9' ? text[1] - '0' : text[1] - 'a' + 10;

        out[n++] = (uint8_t)(hi * 16 + lo);
    }
    return n;
}

/* The pairing primitives are new code on this ARM target: check them on RFC
 * vectors first (RFC 8032 7.1 test 1, RFC 7748 6.1, RFC 8439 2.8.2 tag,
 * HKDF-SHA512 from Python), and time one Ed25519 signature. */
static int airplay_crypto_selftest(void)
{
    uint8_t a[64], b[64], c[128], tag[16];
    const char *failed = NULL;
    const char *aad = "\x50\x51\x52\x53\xc0\xc1\xc2\xc3\xc4\xc5\xc6\xc7";
    const char *text = "Ladies and Gentlemen of the class of '99: If I could offer you only one "
                       "tip for the future, sunscreen would be it.";
    long started = elapsed_since_start(), sign_ms;
    size_t i;

    unhex(a, "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60");
    unhex(c, "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bac"
             "c61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b");
    if (syncplay_ed25519_public(b, a) != 0 ||
        memcmp(b, "\xd7\x5a\x98\x01\x82\xb1\x0a\xb7\xd5\x4b\xfe\xd3\xc9\x64\x07\x3a"
                  "\x0e\xe1\x72\xf3\xda\xa6\x23\x25\xaf\x02\x1a\x68\xf7\x07\x51\x1a", 32) != 0)
        failed = "ed25519_public";
    else if (syncplay_ed25519_sign(c + 64, a, b, NULL, 0) != 0 || memcmp(c, c + 64, 64) != 0)
        failed = "ed25519_sign";
    else if (syncplay_ed25519_verify(c, b, NULL, 0) != 0)
        failed = "ed25519_verify";
    sign_ms = elapsed_since_start() - started;
    if (failed == NULL) {
        unhex(a, "77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a");
        unhex(c, "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a");
        if (syncplay_x25519(b, a, NULL) != 0 || memcmp(b, c, 32) != 0)
            failed = "x25519";
    }
    if (failed == NULL) {
        unhex(a, "808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f");
        unhex(b, "070000004041424344454647");
        unhex(c, "1ae10b594f09e26a7e902ecbd0600691");
        {
            uint8_t sealed[128];

            syncplay_aead_seal(a, b, (const uint8_t *)aad, 12, (const uint8_t *)text,
                               strlen(text), sealed, tag);
            if (memcmp(tag, c, 16) != 0 ||
                syncplay_aead_open(a, b, (const uint8_t *)aad, 12, sealed, strlen(text), tag,
                                   sealed) != 0 ||
                memcmp(sealed, text, strlen(text)) != 0)
                failed = "chacha20_poly1305";
        }
    }
    if (failed == NULL) {
        for (i = 0; i < 32; i++)
            a[i] = (uint8_t)i;
        unhex(c, "52890146745a52e57b82b859a7a3679c7f3d40bb295b055a0c8fa8af92a3746d");
        if (syncplay_hkdf_sha512(b, 32, a, 32, "Pair-Setup-Encrypt-Salt",
                                 "Pair-Setup-Encrypt-Info") != 0 ||
            memcmp(b, c, 32) != 0)
            failed = "hkdf_sha512";
    }
    if (failed == NULL) {
        /* NIST SP 800-38A F.5.1, two blocks: /auth-setup encrypts with it. */
        unhex(a, "2b7e151628aed2a6abf7158809cf4f3cf0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");
        unhex(b, "6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51");
        unhex(c, "874d6191b620e3261bef6864990db6ce9806f66b7970fdff8617187bb9fffdff");
        if (syncplay_aes128_ctr(a, a + 16, b, 32, b) != 0 || memcmp(b, c, 32) != 0)
            failed = "aes128_ctr";
    }
    if (failed != NULL) {
        printf("airplay_crypto_selftest=failed check=%s\n", failed);
        return -1;
    }
    printf("airplay_crypto_selftest=passed ed25519_ms=%ld total_ms=%ld\n", sign_ms,
           elapsed_since_start() - started);
    return 0;
}

static void airplay_identity_prepare(void)
{
    uint8_t data[1024];
    const char *slash = pair_record_path != NULL ? strrchr(pair_record_path, '/') : NULL;
    const char *how = "created";
    FILE *file;
    size_t size = 0;

    if (airplay_identity_ready)
        return;
    if (airplay_crypto_selftest() != 0) {
        printf("airplay_identity=unavailable\n");
        return;
    }
    if (slash != NULL && (size_t)(slash - pair_record_path) < 380)
        snprintf(airplay_identity_path, sizeof(airplay_identity_path),
                 "%.*s/airplay-accessory.bin", (int)(slash - pair_record_path), pair_record_path);
    file = airplay_identity_path[0] != '\0' ? fopen(airplay_identity_path, "rb") : NULL;
    if (file != NULL) {
        size = fread(data, 1, sizeof(data), file);
        fclose(file);
        if (syncplay_airplay_identity_load(&airplay_identity, data, size) == 0)
            how = "loaded";
        else
            how = "replaced_unreadable";
        OPENSSL_cleanse(data, sizeof(data));
    }
    if (strcmp(how, "loaded") != 0) {
        if (syncplay_airplay_identity_generate(&airplay_identity, airplay_random) != 0) {
            printf("airplay_identity=unavailable\n");
            return;
        }
        printf("airplay_identity_saved=%s\n", airplay_identity_store() == 0 ? "ok" : "failed");
    }
    printf("airplay_identity=%s controllers=%u\n", how, airplay_identity.controller_count);
    syncplay_pairing_init(&airplay_pairing, &airplay_identity, airplay_random);
    airplay_identity_ready = 1;
}

static void airplay_send_to(struct airplay_conn *c, const struct airplay_peer *peer, uint8_t flags, uint32_t sequence,
                            const uint8_t *payload, size_t size, uint16_t mss)
{
    struct syncplay_tcp6_segment segment;
    uint8_t frame[SYNCPLAY_ETHERNET_HEADER + SYNCPLAY_IPV6_HEADER + 24 + AIRPLAY_SEGMENT];
    size_t length;

    memset(&segment, 0, sizeof(segment));
    memcpy(segment.source_mac, ncm_host_mac, 6);
    memcpy(segment.destination_mac, peer->mac, 6);
    memcpy(segment.source, ncm_host_address, 16);
    memcpy(segment.destination, peer->ip, 16);
    segment.source_port = c->port;
    segment.destination_port = peer->port;
    segment.sequence = sequence;
    segment.acknowledgement = peer->next;
    segment.flags = flags;
    segment.window = AIRPLAY_WINDOW;
    segment.payload = payload;
    segment.payload_size = size;
    length = syncplay_tcp6_build(&segment, mss, frame, sizeof(frame));
    if (length == 0 || !ncm_transmit(frame, length))
        c->send_failures++;
}

static void airplay_send(struct airplay_conn *c, uint8_t flags, uint32_t sequence, const uint8_t *payload, size_t size,
                         uint16_t mss)
{
    airplay_send_to(c, &c->peer, flags, sequence, payload, size, mss);
}

/* Send bytes from tx starting at offset, in segments. */
static void airplay_send_range(struct airplay_conn *c, size_t offset, size_t size)
{
    size_t done = 0;

    while (done < size) {
        size_t n = size - done > AIRPLAY_SEGMENT ? AIRPLAY_SEGMENT : size - done;

        airplay_send(c, SYNCPLAY_TCP6_PSH | SYNCPLAY_TCP6_ACK,
                     c->our_una + (uint32_t)(offset + done), c->tx + offset + done, n,
                     0);
        done += n;
    }
}

static int airplay_queue(struct airplay_conn *c, const uint8_t *data, size_t size, long now)
{
    size_t offset = c->tx_size;

    if (c->state != 2 || size > AIRPLAY_TX_CAPACITY - c->tx_size) {
        c->send_failures++;
        return -1;
    }
    memcpy(c->tx + offset, data, size);
    c->tx_size += size;
    c->our_next += (uint32_t)size;
    c->bytes_out += size;
    airplay_send_range(c, offset, size);
    c->tx_sent_ms = now;
    c->tx_resends = 0;
    return 0;
}

/* Keep letters, digits and a few URL characters; stop at a query. */
static void print_token(const char *key, const char *value, size_t size)
{
    char clean[64];
    size_t i, j = 0;

    for (i = 0; i < size && value[i] != '?' && j + 1 < sizeof(clean); i++) {
        char c = value[i];

        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            c == '/' || c == '.' || c == '-' || c == '_')
            clean[j++] = c;
    }
    clean[j] = '\0';
    printf("%s%s", key, j > 0 ? clean : "none");
}

/* The path as print_token keeps it, with each all-digit segment (a session
 * number) printed as N. */
static void print_path(const char *value, size_t size)
{
    char clean[64];
    size_t i, j = 0, start = 0;

    printf(" path:");
    for (i = 0; i < size && value[i] != '?' && j + 1 < sizeof(clean); i++) {
        char c = value[i];

        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            c == '/' || c == '.' || c == '-' || c == '_')
            clean[j++] = c;
    }
    clean[j] = '\0';
    if (j == 0) {
        printf("none");
        return;
    }
    for (i = 0; i <= j; i++) {
        if (i == j || clean[i] == '/') {
            size_t k, digits = i > start;

            for (k = start; k < i; k++)
                if (clean[k] < '0' || clean[k] > '9')
                    digits = 0;
            if (digits)
                printf("N");
            else
                printf("%.*s", (int)(i - start), clean + start);
            if (i < j)
                printf("/");
            start = i + 1;
        }
    }
}

static int header_is(const char *line, size_t size, const char *name)
{
    size_t n = strlen(name), i;

    if (size <= n || line[n] != ':')
        return 0;
    for (i = 0; i < n; i++) {
        char a = line[i], b = name[i];

        if (a >= 'A' && a <= 'Z')
            a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z')
            b = (char)(b - 'A' + 'a');
        if (a != b)
            return 0;
    }
    return 1;
}

/* One parsed RTSP request (pointers into the receive buffer). */
struct airplay_request {
    const char *head, *method, *path, *protocol;
    size_t head_size, method_size, path_size, protocol_size;
    const uint8_t *body;
    size_t body_size;
    long content_length;
    char cseq[16];
};

/* Find a header's value in the head; returns its size or -1. */
static long header_value(const struct airplay_request *r, const char *name, const char **value)
{
    const char *p = memchr(r->head, '\n', r->head_size), *end = r->head + r->head_size;

    while (p != NULL && p + 1 < end) {
        const char *line = p + 1, *next = memchr(line, '\n', (size_t)(end - line));
        size_t size = next != NULL ? (size_t)(next - line) : (size_t)(end - line);

        if (size > 0 && line[size - 1] == '\r')
            size--;
        if (header_is(line, size, name)) {
            const char *v = line + strlen(name) + 1;

            while (v < line + size && *v == ' ')
                v++;
            *value = v;
            return (long)(line + size - v);
        }
        p = next;
    }
    return -1;
}

/* Print a request's shape: method, path without query, protocol, header
 * names, the content type and the body sizes. */
static void airplay_print_request(struct airplay_conn *c, const char *prefix, const struct airplay_request *r, long now)
{
    const char *p = memchr(r->head, '\n', r->head_size), *end = r->head + r->head_size, *v;
    unsigned names = 0;
    long n;

    printf("%s=received n:%u t_ms=%ld bytes=%lu ", prefix, c->requests, now,
           (unsigned long)(r->head_size + r->body_size));
    print_token("method:", r->method, r->method_size);
    print_path(r->path, r->path_size);
    printf(" query:%s", memchr(r->path, '?', r->path_size) != NULL ? "yes" : "no");
    print_token(" protocol:", r->protocol, r->protocol_size);
    printf("\n%s_headers=", prefix);
    while (p != NULL && p + 1 < end) {
        const char *line = p + 1, *next = memchr(line, '\n', (size_t)(end - line));
        size_t size = next != NULL ? (size_t)(next - line) : (size_t)(end - line);
        const char *colon = memchr(line, ':', size);

        if (colon != NULL && colon > line)
            print_token(names++ == 0 ? "" : ",", line, (size_t)(colon - line));
        p = next;
    }
    printf("%s\n", names == 0 ? "none" : "");
    if ((n = header_value(r, "Content-Type", &v)) >= 0) {
        printf("%s_content_type=", prefix);
        print_token("", v, (size_t)n);
        printf("\n");
    }
    printf("%s_body=declared:%ld received:%lu\n", prefix, r->content_length,
           (unsigned long)r->body_size);
}

/* Answer 200 with a body, 200 without one (content_type ""), or 400
 * (content_type NULL); encrypted once pair-verify has completed. */
static void airplay_respond(struct airplay_conn *c, const struct airplay_request *r, const char *content_type,
                            const uint8_t *body, size_t size, long now)
{
    static uint8_t message[6144], sealed[6144 + 256];
    int head = content_type == NULL
                   ? snprintf((char *)message, sizeof(message),
                              "RTSP/1.0 400 Bad Request\r\nCSeq: %s\r\n"
                              "Content-Length: 0\r\n\r\n",
                              r->cseq)
               : content_type[0] == '\0'
                   ? snprintf((char *)message, sizeof(message),
                              "RTSP/1.0 200 OK\r\nCSeq: %s\r\nContent-Length: 0\r\n\r\n",
                              r->cseq)
                   : snprintf((char *)message, sizeof(message),
                              "RTSP/1.0 200 OK\r\nContent-Type: %s\r\nCSeq: %s\r\n"
                              "Content-Length: %lu\r\n\r\n",
                              content_type, r->cseq, (unsigned long)size);
    size_t total;

    if (head <= 0 || (size_t)head + size > sizeof(message)) {
        c->send_failures++;
        return;
    }
    if (size > 0)
        memcpy(message + head, body, size);
    total = (size_t)head + size;
    if (c->encrypted) {
        total = syncplay_control_encrypt(&c->cipher, message, total, sealed, sizeof(sealed));
        if (total == 0 || airplay_queue(c, sealed, total, now) != 0)
            return;
    } else if (airplay_queue(c, message, total, now) != 0) {
        return;
    }
    c->responses++;
}

static void airplay_finish(long now)
{
    if (airplay.finished_ms == 0)
        airplay.finished_ms = now;
}

static void airplay_pairing_step(const struct airplay_request *r, int verify, long now)
{
    uint8_t out[1024];
    size_t size = 0;
    long started = elapsed_since_start(), spent;
    enum syncplay_pairing_event event;

    if (!airplay_identity_ready) {
        airplay.unanswered++;
        airplay_finish(now);
        return;
    }
    event = verify ? syncplay_pair_verify(&airplay_pairing, r->body, r->body_size, out,
                                          sizeof(out), &size)
                   : syncplay_pair_setup(&airplay_pairing, r->body, r->body_size, out,
                                         sizeof(out), &size);
    spent = elapsed_since_start() - started;
    airplay_last_event = event;
    if (event == SYNCPLAY_PAIRING_SETUP_M2_SENT) {
        printf("airplay_pair_setup_m1=method:%d flags:", airplay_pairing.m1_method);
        if (airplay_pairing.m1_flags < 0)
            printf("none\n");
        else
            printf("0x%lx\n", (unsigned long)airplay_pairing.m1_flags);
    }
    printf("airplay_pairing=%s compute_ms=%ld t_ms=%ld\n", syncplay_pairing_event_name(event),
           spent, now + spent);
    if (size > 0)
        airplay_respond(&airplay, r, "application/pairing+tlv8", out, size, now + spent);
    else
        airplay.unanswered++;
    OPENSSL_cleanse(out, sizeof(out));
    airplay.extend_until = elapsed_since_start() + AIRPLAY_PAIRING_LISTEN_MS;
    switch (event) {
    case SYNCPLAY_PAIRING_SETUP_M6_SENT:
        checkpoint("airplay_pair_setup");
        if (airplay_pairing.identity_changed) {
            printf("airplay_identity_saved=%s controllers=%u\n",
                   airplay_identity_store() == 0 ? "ok" : "failed",
                   airplay_identity.controller_count);
            airplay_pairing.identity_changed = 0;
        }
        break;
    case SYNCPLAY_PAIRING_VERIFY_M4_SENT:
        /* The response above left in plaintext; everything after it on
         * this connection is encrypted (DiPlay AirPlaySession.runControl). */
        syncplay_control_cipher_init(&airplay.cipher, airplay_pairing.read_key,
                                     airplay_pairing.write_key);
        airplay.encrypted = 1;
        printf("airplay_control=encrypted t_ms=%ld\n", elapsed_since_start());
        checkpoint("airplay_pair_verify");
        break;
    case SYNCPLAY_PAIRING_SETUP_PROOF_REJECTED:
    case SYNCPLAY_PAIRING_SETUP_M5_REJECTED:
    case SYNCPLAY_PAIRING_VERIFY_UNKNOWN_CONTROLLER:
    case SYNCPLAY_PAIRING_VERIFY_REJECTED:
    case SYNCPLAY_PAIRING_UNEXPECTED:
        airplay_finish(now);
        break;
    default:
        break;
    }
}

/* Whether the request's path, without its query, ends with suffix. */
static int path_ends(const struct airplay_request *r, const char *suffix)
{
    const char *query = memchr(r->path, '?', r->path_size);
    size_t size = query != NULL ? (size_t)(query - r->path) : r->path_size, n = strlen(suffix);

    return size >= n && memcmp(r->path + size - n, suffix, n) == 0;
}

static int method_is(const struct airplay_request *r, const char *method)
{
    return r->method_size == strlen(method) && memcmp(r->method, method, r->method_size) == 0;
}

/* For a binary plist body: the top-level key names and value types
 * (s string, i integer, b boolean, D data, a array, d dictionary, r real),
 * and the type numbers of a "streams" array. Values are never printed. */
static void airplay_print_plist(const char *prefix, const struct airplay_request *r)
{
    struct syncplay_bplist_reader reader;
    struct syncplay_bplist_value root, key, value, entry, field;
    uint64_t i, index;

    if (syncplay_bplist_open(&reader, r->body, r->body_size) != 0 ||
        syncplay_bplist_get(&reader, reader.top, &root) != 0 || root.type != 'd') {
        if (r->body_size > 0)
            printf("%s_plist=%s\n", prefix, r->body_size >= 8 &&
                   memcmp(r->body, "bplist00", 8) == 0 ? "unreadable" : "none");
        return;
    }
    printf("%s_plist=keys:%lu", prefix, (unsigned long)root.count);
    for (i = 0; i < root.count && i < 32; i++) {
        if (syncplay_bplist_child(&reader, &root, i, &index) != 0 ||
            syncplay_bplist_get(&reader, index, &key) != 0 || key.type != 's' ||
            syncplay_bplist_child(&reader, &root, root.count + i, &index) != 0 ||
            syncplay_bplist_get(&reader, index, &value) != 0)
            break;
        print_token(i == 0 ? " " : ",", (const char *)key.payload, (size_t)key.count);
        printf(":%c", value.type);
    }
    printf("\n");
    /* The "type" of a command is a protocol name: print it when it is one
     * plain word. */
    if (syncplay_bplist_lookup(&reader, &root, "type", &index) == 0 &&
        syncplay_bplist_get(&reader, index, &value) == 0 && value.type == 's' &&
        value.count > 0 && value.count <= 40) {
        uint64_t k;
        int plain = 1;

        for (k = 0; k < value.count; k++) {
            char ch = (char)value.payload[k];

            if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')))
                plain = 0;
        }
        if (plain)
            printf("%s_type=%.*s\n", prefix, (int)value.count, (const char *)value.payload);
    }
    if (syncplay_bplist_lookup(&reader, &root, "streams", &index) == 0 &&
        syncplay_bplist_get(&reader, index, &value) == 0 && value.type == 'a') {
        printf("%s_streams=count:%lu types:", prefix, (unsigned long)value.count);
        for (i = 0; i < value.count && i < 8; i++) {
            if (i > 0)
                printf(",");
            if (syncplay_bplist_child(&reader, &value, i, &index) == 0 &&
                syncplay_bplist_get(&reader, index, &entry) == 0 &&
                syncplay_bplist_lookup(&reader, &entry, "type", &index) == 0 &&
                syncplay_bplist_get(&reader, index, &field) == 0 && field.type == 'i')
                printf("%ld", (long)field.integer);
            else
                printf("?");
        }
        printf("%s\n", value.count == 0 ? "none" : "");
        for (i = 0; i < value.count && i < 8; i++) {
            uint64_t k;

            if (syncplay_bplist_child(&reader, &value, i, &index) != 0 ||
                syncplay_bplist_get(&reader, index, &entry) != 0 || entry.type != 'd')
                continue;
            printf("%s_stream=n:%lu keys:%lu", prefix, (unsigned long)i,
                   (unsigned long)entry.count);
            for (k = 0; k < entry.count && k < 32; k++) {
                if (syncplay_bplist_child(&reader, &entry, k, &index) != 0 ||
                    syncplay_bplist_get(&reader, index, &key) != 0 || key.type != 's' ||
                    syncplay_bplist_child(&reader, &entry, entry.count + k, &index) != 0 ||
                    syncplay_bplist_get(&reader, index, &field) != 0)
                    break;
                print_token(k == 0 ? " " : ",", (const char *)key.payload, (size_t)key.count);
                printf(":%c", field.type);
            }
            printf("\n");
        }
    }
}

/* MFi-SAP /auth-setup with the owner's identity (DiPlay MfiSapAuthSetup):
 * the local P-256 provider is MFi 3, so the digest is SHA-256. */
static void airplay_auth_setup(const struct airplay_request *r, long now)
{
    static uint8_t out[2048];
    uint8_t secret[32];
    size_t size = 0;
    long started = elapsed_since_start(), spent;
    enum syncplay_auth_setup_result result = SYNCPLAY_AUTH_SETUP_CRYPTO_FAILED;

    if (mfi_provider_ready && airplay_random(secret, sizeof(secret)) == 0)
        result = syncplay_airplay_auth_setup(r->body, r->body_size, secret, &mfi_provider, 3,
                                             out, sizeof(out), &size);
    OPENSSL_cleanse(secret, sizeof(secret));
    spent = elapsed_since_start() - started;
    if (result == SYNCPLAY_AUTH_SETUP_OK) {
        airplay.auth_setups++;
        printf("airplay_auth_setup=sent bytes=%lu certificate_bytes=%lu compute_ms=%ld t_ms=%ld\n",
               (unsigned long)size, (unsigned long)(size - 40 - 64), spent, now + spent);
        airplay_respond(&airplay, r, "application/octet-stream", out, size, now + spent);
        checkpoint("airplay_auth_setup");
        airplay.extend_until = elapsed_since_start() + AIRPLAY_PAIRING_LISTEN_MS;
    } else {
        airplay.auth_setup_failures++;
        printf("airplay_auth_setup=failed reason=%s t_ms=%ld\n",
               syncplay_auth_setup_result_name(result), now + spent);
        airplay_respond(&airplay, r, NULL, NULL, 0, now + spent);
        airplay_finish(now);
    }
}

/* /info: one 800x480 display at 30 fps (the SYNC 3 8-inch screen), touch,
 * knob, media and telephony HID devices, no audio yet. */
static void airplay_info(const struct airplay_request *r, long now)
{
    static uint8_t out[6144];
    struct syncplay_airplay_info info;
    char device_id[18];
    size_t size = 0;

    if (syncplay_airplay_device_id(airplay_identity.public_key, device_id) == 0) {
        info.name = "SyncPlay";
        info.model = "SyncPlay APIM";
        info.manufacturer = "SyncPlay";
        info.device_id = device_id;
        info.source_version = "950.7.1";
        info.display_uuid = "e5f7a68d-7b0f-4305-984b-974f677a150b";
        info.width = 800;
        info.height = 480;
        info.width_mm = 175;
        info.height_mm = 105;
        /* Revision 57 (owner): 60 pictures a second offered to the iPhone
         * (30 before); the hardware decoder takes about 5 ms a picture and
         * the copy to the window about 10 ms.
         * Revision 62: back to 30. The r60 car session received up to 45
         * pictures a second; at 10.8 ms of CPU copy each, the Ford HMI was
         * starved (the app missed its 5 s view heartbeat three times) and
         * the owner found CarPlay sluggish and crashing. */
        info.fps = 30;
        info.audio = audio_enabled;
        size = syncplay_airplay_info_plist(&info, out, sizeof(out));
    }
    if (size == 0) {
        printf("airplay_info=failed t_ms=%ld\n", now);
        airplay_respond(&airplay, r, NULL, NULL, 0, now);
        airplay_finish(now);
        return;
    }
    airplay.infos++;
    printf("airplay_info=sent bytes=%lu display=800x480 fps=30 audio=%s hid=4 t_ms=%ld\n",
           (unsigned long)size, audio_enabled ? "pcm48k" : "none", now);
    airplay_respond(&airplay, r, "application/x-apple-binary-plist", out, size, now);
    checkpoint("airplay_info");
    airplay.extend_until = elapsed_since_start() + AIRPLAY_PAIRING_LISTEN_MS;
}

static void request_cseq(struct airplay_request *r)
{
    const char *v;
    long n = header_value(r, "CSeq", &v);
    size_t i, j = 0;

    for (i = 0; n > 0 && i < (size_t)n && j + 1 < sizeof(r->cseq); i++)
        if (v[i] >= '0' && v[i] <= '9')
            r->cseq[j++] = v[i];
    r->cseq[j] = '\0';
    if (j == 0)
        strcpy(r->cseq, "0");
}

static void video_info(const char *state);
static void player_frame(const uint8_t *frame, size_t size, int idr, long now);
static void live_query_value(const char *query, const char *key, char *out, size_t capacity);

/* Revisions 29 and 30: the CarPlay screen, live, on the SYNC screen.
 *
 * r29 showed that the APIM's player (Qt Multimedia over QNX mm-renderer)
 * plays a transport stream file in RAM while it grows, and that its HTTP
 * input blocks the Custom Apps screen (and was followed by a crash), so
 * r30 keeps only the file. The file (SYNCPLAY_LIVE_FILE_PREFIX-N.ts)
 * starts with the first IDR; the SyncPlay - CarPlay app asks the probe's
 * local control server for a fresh one (GET /start): it begins with every
 * picture since the last IDR, stamped to show at once, so the player
 * starts near the live edge, and the iPhone is asked for a new IDR
 * (forceKeyFrame). The app's touches come in as GET /touch?p=slot,down,x,y
 * [;slot,down,x,y] in CarPlay pixels and go to the iPhone as HID reports on
 * the event channel (hidSendReport, DiPlay AirPlaySession.sendTouch). The
 * server answers each request and closes; it serves no video. The report
 * counts requests and reports; it never prints picture content or touch
 * positions. */
#ifndef SYNCPLAY_LIVE_PORT
#define SYNCPLAY_LIVE_PORT 7100
#endif
#ifndef SYNCPLAY_LIVE_FILE_PREFIX
#define SYNCPLAY_LIVE_FILE_PREFIX "/fs/tmpfs/syncplay-live"
#endif
/* Revision 32: a fresh file is offered to the app only once it holds this
 * much real-time content. Revision 33: 1 s, as r31's live-2, the only file
 * that has played since r30 (r32's 2 s files were all refused). */
#ifndef SYNCPLAY_LIVE_READY_MS
#define SYNCPLAY_LIVE_READY_MS 1000
#endif
#define SYNCPLAY_DISPLAY_UUID "e5f7a68d-7b0f-4305-984b-974f677a150b"
#define SYNCPLAY_TOUCH_UUID "2a2a2a2a"
enum {
    LIVE_CLIENTS = 6,
    LIVE_STORE = 2097152,
    LIVE_ANSWER = 512,
    LIVE_ES = AIRPLAY_SCREEN_BODY + 65536,
    LIVE_FILE_MAX = 12582912,
    LIVE_TABLES_MS = 1000,
    LIVE_LEAD_MS = 200,
    LIVE_REQUEST_MS = 3000,
    LIVE_BASE_MS = 1000,
    /* Revision 31: null packets keep data ahead of the reader (r30's player
     * stopped at the end of a file started at the live edge): 256 kB at
     * once, then LIVE_PAD_RATE a second with a PCR every step. Revision 32
     * spread them over time only, with the tables, at 125 kB/s, and every
     * file was refused; revision 33 goes back to r31's shape, the one that
     * played (half the rate when /fs/tmpfs is short). */
    LIVE_PAD_START = 262144,
    LIVE_PAD_RATE = 62500, /* bytes a second */
    LIVE_PAD_MS = 100,
    LIVE_EVENTS_PRINTED = 60,
    /* Revision 32: every /start asks the iPhone for a key frame and the new
     * file begins at it (r31's later files began with every picture since
     * the session's only IDR, squeezed into 200 ms, and were all refused).
     * Revision 33: the request is repeated every LIVE_IDR_WAIT_MS until the
     * IDR comes; the stored pictures are never used (r32's first file was
     * such a fallback, the first key frame coming 3.7 s after the request,
     * and no file has played after a session's first refusal). The answer
     * waits for SYNCPLAY_LIVE_READY_MS of content, at most
     * LIVE_START_WAIT_MS, then 503. */
    LIVE_IDR_WAIT_MS = 1500,
    LIVE_START_WAIT_MS = 7000,
    LIVE_FILES_PRINTED = 80
};

struct live_client {
    int fd, state; /* state: 0 free, 1 reading the request, 2 answering */
    char request[1024];
    size_t request_size;
    uint8_t answer[LIVE_ANSWER];
    size_t head, tail;
    long opened_ms;
    unsigned wait_after; /* state 3: waiting for a file numbered above this */
};

static struct {
    int listen_fd, listening, ended;
    long until_ms;
    const char *state;
    unsigned clients, refused, starts, touches, reports_sent, report_failures, bad_touches;
    unsigned keyframes, command_failures, command_responses, command_ok, others;
    unsigned event_cseq;
    long first_start_ms, first_touch_ms;
    int start_reported;
    struct live_client client[LIVE_CLIENTS];
    /* Every picture since the last IDR: [u32 size][u8 idr][picture]. */
    size_t store_size;
    unsigned store_frames, store_overflows;
    int store_open, store_full;
    FILE *file;
    const char *file_state;
    char file_path[sizeof(SYNCPLAY_LIVE_FILE_PREFIX) + 16];
    unsigned file_number;
    struct syncplay_ts file_ts;
    long file_base_ms, file_tables_ms;
    unsigned long file_bytes, file_frames, file_catchup, file_padded, padded_total;
    long file_pad_ms;
    unsigned app_events;
    uint64_t file_last_pts;
    int start_pending;
    long start_pending_ms, free_kb;
    unsigned start_waits, start_timeouts, rerequests, files_printed;
    unsigned long pad_rate, file_max;
    unsigned views;
} live = { .listen_fd = -1, .state = "none", .file_state = "none" };
static uint8_t live_store[LIVE_STORE];
static uint8_t live_es[LIVE_ES];
static uint8_t live_ts_out[LIVE_ES + LIVE_ES / 16 + 4096];

static void live_set_state(const char *state)
{
    live.state = state;
    video_info(airplay_video.record_result != NULL ? airplay_video.record_result :
               airplay_video.recording ? "recording" : "waiting");
}

/* The picture as Annex-B in live_es. Returns its size, or 0. */
static size_t live_annexb(const uint8_t *frame, size_t size, int idr)
{
    size_t written = 0;

    if (!airplay_video.config_ok ||
        syncplay_annexb_unit(airplay_video.config.sps, airplay_video.config.sps_size,
                             airplay_video.config.pps, airplay_video.config.pps_size,
                             airplay_video.config.length_size, frame, size, idr, live_es,
                             sizeof(live_es), &written) != 0)
        return 0;
    return written;
}

static uint64_t live_ticks(long ms)
{
    return (uint64_t)(ms < 0 ? 0 : ms) * 90u;
}

/* Pictures can arrive in the same millisecond: keep the PTS rising by at
 * least 1 ms, as demultiplexers expect. */
static uint64_t live_next_pts(uint64_t *last, uint64_t pts)
{
    if (*last != 0 && pts <= *last)
        pts = *last + 90u;
    *last = pts;
    return pts;
}

/* Revision 32: each file's end is printed as it happens (r31's report was
 * cut before its summary). */
static void live_file_close(const char *state)
{
    int error = strcmp(state, "write_failed") == 0 ? errno : 0;

    if (live.file != NULL) {
        long now = elapsed_since_start();

        fclose(live.file);
        live.file = NULL;
        if (++live.files_printed <= LIVE_FILES_PRINTED)
            printf("airplay_live_file_end=n:%u reason:%s bytes:%lu frames:%lu padded:%lu "
                   "age_ms:%ld errno:%d t_ms=%ld\n",
                   live.file_number, state, live.file_bytes, live.file_frames, live.file_padded,
                   now - live.file_base_ms, error, now);
    }
    live.file_state = state;
}

/* Free space where the live files go, in kB, or -1. */
static long live_free_kb(void)
{
    char dir[sizeof(SYNCPLAY_LIVE_FILE_PREFIX) + 2];
    char *slash;
    struct statvfs s;
    unsigned long long unit;

    memcpy(dir, SYNCPLAY_LIVE_FILE_PREFIX, sizeof(SYNCPLAY_LIVE_FILE_PREFIX));
    slash = strrchr(dir, '/');
    if (slash == NULL)
        memcpy(dir, ".", 2);
    else if (slash == dir)
        slash[1] = '\0';
    else
        *slash = '\0';
    if (statvfs(dir, &s) != 0)
        return -1;
    unit = s.f_frsize != 0 ? (unsigned long long)s.f_frsize : (unsigned long long)s.f_bsize;
    return (long)((unsigned long long)s.f_bavail * unit / 1024u);
}

/* Append one picture (Annex-B in live_es) to the file: a PCR, then the
 * PES; the tables every second. */
static int live_file_unit(size_t es_size, int idr, uint64_t pts, long now)
{
    uint8_t packets[2 * SYNCPLAY_TS_PACKET];
    size_t written = 0;
    int ok = 1;

    if (now - live.file_tables_ms >= LIVE_TABLES_MS) {
        syncplay_ts_tables(&live.file_ts, packets);
        ok = fwrite(packets, 1, sizeof(packets), live.file) == sizeof(packets);
        live.file_bytes += sizeof(packets);
        live.file_tables_ms = now;
    }
    syncplay_ts_pcr(&live.file_ts, pts - live_ticks(LIVE_LEAD_MS), packets);
    ok = ok && fwrite(packets, 1, SYNCPLAY_TS_PACKET, live.file) == SYNCPLAY_TS_PACKET;
    live.file_bytes += SYNCPLAY_TS_PACKET;
    ok = ok && syncplay_ts_pes(&live.file_ts, live_es, es_size, pts, 0, 0, idr, live_ts_out,
                               sizeof(live_ts_out), &written) == 0 &&
         fwrite(live_ts_out, 1, written, live.file) == written;
    live.file_bytes += written;
    live.file_frames++;
    return ok ? 0 : -1;
}

/* Null packets up to the file's padding schedule (live.pad_rate bytes a
 * second since the file began), with a PCR each step so the clock moves on
 * a still screen. */
static void live_file_pad(long now)
{
    static uint8_t chunk[348 * SYNCPLAY_TS_PACKET];
    unsigned long due;
    size_t n = 0, cap = sizeof(chunk) / SYNCPLAY_TS_PACKET;

    if (live.file == NULL)
        return;
    due = LIVE_PAD_START + (unsigned long)(now - live.file_base_ms) * (live.pad_rate / 1000u);
    if (live.file_padded > 0 && now - live.file_pad_ms < LIVE_PAD_MS)
        return;
    live.file_pad_ms = now;
    syncplay_ts_pcr(&live.file_ts,
                    live_ticks(now - live.file_base_ms + LIVE_BASE_MS - LIVE_LEAD_MS), chunk);
    n = 1;
    while (live.file_padded + (n * SYNCPLAY_TS_PACKET) <= due) {
        if (n == cap) {
            if (fwrite(chunk, SYNCPLAY_TS_PACKET, n, live.file) != n) {
                live_file_close("write_failed");
                return;
            }
            live.file_bytes += n * SYNCPLAY_TS_PACKET;
            live.file_padded += n * SYNCPLAY_TS_PACKET;
            live.padded_total += n * SYNCPLAY_TS_PACKET;
            n = 0;
            continue;
        }
        syncplay_ts_null(chunk + n * SYNCPLAY_TS_PACKET);
        n++;
    }
    if (n > 0 && fwrite(chunk, SYNCPLAY_TS_PACKET, n, live.file) != n) {
        live_file_close("write_failed");
        return;
    }
    live.file_bytes += n * SYNCPLAY_TS_PACKET;
    live.file_padded += n * SYNCPLAY_TS_PACKET;
    live.padded_total += n * SYNCPLAY_TS_PACKET;
    if (fflush(live.file) != 0)
        live_file_close("write_failed");
    else if (live.file_bytes >= live.file_max)
        live_file_close("full");
}

/* A new file: the previous one is removed (a player still reading it keeps
 * its handle), and the pictures since the last IDR go first, stamped
 * between the PCR and the first live picture so they show at once. */
static void live_file_start(long now, const char *why)
{
    uint64_t low = live_ticks(LIVE_BASE_MS - LIVE_LEAD_MS) + 1, span = live_ticks(LIVE_LEAD_MS) - 2;
    unsigned i = 0, count = live.store_frames;
    size_t at = 0;

    live_file_close("replaced");
    if (live.file_path[0] != '\0')
        (void)remove(live.file_path);
    live.file_number++;
    snprintf(live.file_path, sizeof(live.file_path), "%s-%u.ts", SYNCPLAY_LIVE_FILE_PREFIX,
             live.file_number);
    live.file = fopen(live.file_path, "wb");
    live.file_bytes = live.file_frames = live.file_catchup = live.file_padded = 0;
    live.file_last_pts = 0;
    if (live.file == NULL) {
        live.file_state = "open_failed";
        return;
    }
    live.file_state = "writing";
    live.file_base_ms = now;
    live.file_tables_ms = now - LIVE_TABLES_MS;
    syncplay_ts_init(&live.file_ts);
    while (at < live.store_size) {
        uint32_t size = ((uint32_t)live_store[at] << 24) | ((uint32_t)live_store[at + 1] << 16) |
                        ((uint32_t)live_store[at + 2] << 8) | live_store[at + 3];
        int idr = live_store[at + 4];
        size_t es_size = live_annexb(live_store + at + 5, size, idr);
        uint64_t pts = low + (count > 1 ? span * i / (count - 1) : 0);

        live.file_last_pts = pts;
        if (es_size == 0 || live_file_unit(es_size, idr, pts, now) != 0) {
            live_file_close("write_failed");
            return;
        }
        live.file_catchup++;
        i++;
        at += 5 + size;
    }
    if (++live.files_printed <= LIVE_FILES_PRINTED)
        printf("airplay_live_file=n:%u why:%s catchup:%lu catchup_bytes:%lu free_kb:%ld "
               "t_ms=%ld\n",
               live.file_number, why, live.file_catchup, live.file_bytes, live_free_kb(), now);
    if (fflush(live.file) != 0)
        live_file_close("write_failed");
    else
        live_file_pad(now);
}

/* A picture as it arrives: into the store and the file. */
static void live_on_frame(const uint8_t *frame, size_t size, int idr, long now)
{
    size_t es_size;

    if (live.ended || !airplay_video.config_ok)
        return;
    if (idr) {
        live.store_size = 0;
        live.store_frames = 0;
        live.store_open = 1;
        live.store_full = 0;
    }
    if (live.store_open && !live.store_full) {
        if (LIVE_STORE - live.store_size < 5 + size) {
            live.store_full = 1;
            live.store_overflows++;
        } else {
            live_store[live.store_size] = (uint8_t)(size >> 24);
            live_store[live.store_size + 1] = (uint8_t)(size >> 16);
            live_store[live.store_size + 2] = (uint8_t)(size >> 8);
            live_store[live.store_size + 3] = (uint8_t)size;
            live_store[live.store_size + 4] = (uint8_t)(idr != 0);
            memcpy(live_store + live.store_size + 5, frame, size);
            live.store_size += 5 + size;
            live.store_frames++;
        }
    }
    player_frame(frame, size, idr, now);
    if (live.store_open && live.file_number == 0) {
        live_file_start(now, "first");
        live_set_state("ready");
        return;
    }
    /* Revision 32: the key frame a /start asked for begins the new file
     * (with the 256 kB of null packets right after it, as r31's live-2). */
    if (idr && live.start_pending) {
        live.start_pending = 0;
        live_file_start(now, "idr");
        return;
    }
    if (live.file == NULL)
        return;
    es_size = live_annexb(frame, size, idr);
    if (es_size == 0)
        return;
    if (live_file_unit(es_size, idr,
                       live_next_pts(&live.file_last_pts,
                                     live_ticks(now - live.file_base_ms + LIVE_BASE_MS)),
                       now) != 0 || fflush(live.file) != 0)
        live_file_close("write_failed");
    else if (live.file_bytes >= live.file_max)
        live_file_close("full");
}

/* Revision 30: a command to the iPhone on the event channel, sealed with
 * the event write key (DiPlay sendCommandLocked). Returns 0 when queued. */
static int event_command(const uint8_t *body, size_t size, long now)
{
    static uint8_t message[1024], sealed[1024 + 256];
    size_t total;
    int head;

    if (airplay_event.state != 2 || !airplay_event.encrypted) {
        live.command_failures++;
        return -1;
    }
    head = snprintf((char *)message, sizeof(message),
                    "POST /command RTSP/1.0\r\nContent-Type: application/x-apple-binary-plist\r\n"
                    "Content-Length: %lu\r\nCSeq: %u\r\n\r\n",
                    (unsigned long)size, ++live.event_cseq);
    if (head <= 0 || (size_t)head + size > sizeof(message)) {
        live.command_failures++;
        return -1;
    }
    memcpy(message + head, body, size);
    total = syncplay_control_encrypt(&airplay_event.cipher, message, (size_t)head + size, sealed,
                                     sizeof(sealed));
    if (total == 0 || airplay_queue(&airplay_event, sealed, total, now) != 0) {
        live.command_failures++;
        return -1;
    }
    return 0;
}

static void live_keyframe(long now)
{
    uint8_t body[256];
    size_t size = syncplay_airplay_keyframe_command(SYNCPLAY_DISPLAY_UUID, body, sizeof(body));

    if (size > 0 && event_command(body, size, now) == 0)
        live.keyframes++;
}

/* Revision 38: the direct player. With SYNCPLAY_PLAYER set by the wrapper,
 * the probe listens on 127.0.0.1:SYNCPLAY_PLAYER_PORT for one client,
 * syncplay-qnx-dce-test --play, a separate process that decodes with the
 * APIM's hardware decoder (TI DCE) and shows the pictures in a QNX Screen
 * window of its own over the SyncPlay - CarPlay app (r35-r37 proved both
 * halves on the APIM). Each record is 'S','P', a type, 0, a 32-bit
 * big-endian length and the payload: 'F' one picture in Annex-B (SPS and
 * PPS before each IDR), 'V' the app's view (on, x, y, w, h as 32-bit
 * big-endian integers, from GET /view). A new client first gets every
 * picture since the last IDR; when the queue is full a picture is dropped
 * and the player waits for the next IDR (a key frame is asked for, at most
 * once a second). Touches still come from the app underneath: the window
 * lets them through. */
#ifndef SYNCPLAY_PLAYER_PORT
#define SYNCPLAY_PLAYER_PORT 7101
#endif
enum { PLAYER_OUT = 2 * 1024 * 1024, PLAYER_HEAD = 8 };
static struct {
    int enabled, listen_fd, fd, wait_idr;
    size_t head, tail;
    unsigned connects, refused, frames, dropped, resyncs, views, catchup, closes, asked;
    unsigned touches; /* revision 46: from the full-screen player */
    unsigned long bytes;
    long last_keyframe_ms;
} player = { .listen_fd = -1, .fd = -1 };
static uint8_t player_out[PLAYER_OUT];

static const char *player_state(void)
{
    return !player.enabled ? "none" : player.fd >= 0 ? "connected" : "listening";
}

static void player_close(const char *why, long now)
{
    if (player.fd < 0)
        return;
    close(player.fd);
    player.fd = -1;
    player.head = player.tail = 0;
    player.closes++;
    printf("airplay_player=closed reason:%s frames:%u dropped:%u t_ms=%ld\n", why, player.frames,
           player.dropped, now);
}

static void player_flush(long now)
{
    while (player.fd >= 0 && player.head < player.tail) {
        ssize_t n = send(player.fd, player_out + player.head, player.tail - player.head, 0);

        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            break;
        if (n <= 0) {
            player_close("send_failed", now);
            return;
        }
        player.head += (size_t)n;
        player.bytes += (unsigned long)n;
    }
    if (player.head == player.tail)
        player.head = player.tail = 0;
    else if (player.head > PLAYER_OUT / 2) {
        memmove(player_out, player_out + player.head, player.tail - player.head);
        player.tail -= player.head;
        player.head = 0;
    }
}

static int player_enqueue(uint8_t type, const uint8_t *payload, size_t size, long now)
{
    uint8_t *p;

    if (player.fd < 0)
        return -1;
    if (PLAYER_OUT - player.tail < PLAYER_HEAD + size)
        player_flush(now);
    if (player.fd < 0 || PLAYER_OUT - player.tail < PLAYER_HEAD + size)
        return -1;
    p = player_out + player.tail;
    p[0] = 'S';
    p[1] = 'P';
    p[2] = type;
    p[3] = 0;
    p[4] = (uint8_t)(size >> 24);
    p[5] = (uint8_t)(size >> 16);
    p[6] = (uint8_t)(size >> 8);
    p[7] = (uint8_t)size;
    memcpy(p + PLAYER_HEAD, payload, size);
    player.tail += PLAYER_HEAD + size;
    return 0;
}

static void player_resync(long now)
{
    player.wait_idr = 1;
    player.resyncs++;
    if (now - player.last_keyframe_ms >= 1000) {
        player.last_keyframe_ms = now;
        live_keyframe(now);
    }
}

/* One picture to the player (Annex-B in live_es). */
static void player_frame(const uint8_t *frame, size_t size, int idr, long now)
{
    size_t es_size;

    if (player.fd < 0 || (player.wait_idr && !idr))
        return;
    es_size = live_annexb(frame, size, idr);
    if (es_size == 0)
        return;
    if (player_enqueue('F', live_es, es_size, now) != 0) {
        player.dropped++;
        player_resync(now);
        return;
    }
    player.wait_idr = 0;
    player.frames++;
    player_flush(now);
}

static void player_listen(long now)
{
    struct sockaddr_in address;
    int one = 1, fd;
    const char *wanted = getenv("SYNCPLAY_PLAYER");

    if (player.enabled || wanted == NULL || wanted[0] == '\0')
        return;
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons(SYNCPLAY_PLAYER_PORT);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&address, sizeof(address)) != 0 || listen(fd, 2) != 0 ||
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK) == -1) {
        printf("airplay_player=unavailable errno:%d t_ms=%ld\n", errno, now);
        close(fd);
        return;
    }
    player.listen_fd = fd;
    player.enabled = 1;
    printf("airplay_player=listening port:%d t_ms=%ld\n", SYNCPLAY_PLAYER_PORT, now);
}

/* A new player gets every picture since the last IDR, then the live ones. */
static void player_accept(long now)
{
    int fd;

    if (!player.enabled || player.listen_fd < 0)
        return;
    while ((fd = accept(player.listen_fd, NULL, NULL)) >= 0) {
        size_t at = 0;
        unsigned sent = 0;

        if (player.fd >= 0 || fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK) == -1) {
            player.refused++;
            close(fd);
            continue;
        }
        player.fd = fd;
        player.connects++;
        player.wait_idr = 1;
        if (live.store_open && !live.store_full) {
            while (at < live.store_size) {
                uint32_t size = ((uint32_t)live_store[at] << 24) | ((uint32_t)live_store[at + 1] << 16) |
                                ((uint32_t)live_store[at + 2] << 8) | live_store[at + 3];
                int idr = live_store[at + 4];

                player_frame(live_store + at + 5, size, idr, now);
                sent++;
                at += 5 + size;
            }
            player.catchup += sent;
        } else {
            player_resync(now);
        }
        printf("airplay_player=connected n:%u catchup:%u waiting_idr:%d t_ms=%ld\n",
               player.connects, sent, player.wait_idr, now);
        video_info(airplay_video.record_result != NULL ? airplay_video.record_result :
                   airplay_video.recording ? "recording" : "waiting");
    }
}

/* The player closing its end. Revision 39: a 'K' from the player asks for
 * a key frame (it reopened its decoder and needs an IDR). */
static void player_touch(int down, int x, int y, long now);

/* Revision 46: the full-screen player takes the touches itself and sends
 * them here as 'T' records (down, x and y as 16-bit big-endian CarPlay
 * pixels), so the screen's own bars never get them. */
static void player_check(long now)
{
    static uint8_t held[64];
    static size_t have;
    ssize_t n;
    size_t i;

    if (player.fd < 0) {
        have = 0;
        return;
    }
    n = recv(player.fd, held + have, sizeof(held) - have, 0);
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
        have = 0;
        player_close("player_left", now);
        return;
    }
    if (n > 0)
        have += (size_t)n;
    for (i = 0; i < have;) {
        if (held[i] == 'K') {
            player.asked++;
            player.last_keyframe_ms = 0;
            player_resync(now);
            i++;
        } else if (held[i] == 'T') {
            if (have - i < 6)
                break;
            player_touch(held[i + 1], (held[i + 2] << 8) | held[i + 3],
                         (held[i + 4] << 8) | held[i + 5], now);
            i += 6;
        } else {
            i++; /* unknown byte */
        }
    }
    memmove(held, held + i, have - i);
    have -= i;
}

static void player_end(long now)
{
    player_close("end", now);
    if (player.listen_fd >= 0)
        close(player.listen_fd);
    player.listen_fd = -1;
}

/* GET /view?on=1&x=&y=&w=&h= from the app: where its picture is, and
 * whether it is in front. */
static void live_view(const char *query, long now)
{
    static const char *const keys[] = { "on", "x", "y", "w", "h" };
    uint8_t payload[20];
    char value[16];
    unsigned i;

    live.views++;
    for (i = 0; i < 5; i++) {
        long v;

        live_query_value(query, keys[i], value, sizeof(value));
        v = strtol(value, NULL, 10);
        if (v < 0 || v > 4096)
            v = 0;
        payload[4 * i] = (uint8_t)(v >> 24);
        payload[4 * i + 1] = (uint8_t)(v >> 16);
        payload[4 * i + 2] = (uint8_t)(v >> 8);
        payload[4 * i + 3] = (uint8_t)v;
    }
    if (player_enqueue('V', payload, sizeof(payload), now) == 0) {
        player.views++;
        player_flush(now);
    }
}

/* "slot,down,x,y" contacts separated by ';' after "p=". Returns how many
 * were read, or -1. */
static int live_touch_parse(const char *query, struct syncplay_touch_contact *contacts)
{
    const char *p = strstr(query, "p=");
    int n = 0;

    if (p == NULL)
        return -1;
    p += 2;
    while (*p != '\0' && *p != ' ' && *p != '&') {
        long v[4];
        int i;

        if (n == SYNCPLAY_TOUCH_SLOTS)
            return -1;
        for (i = 0; i < 4; i++) {
            char *end;

            v[i] = strtol(p, &end, 10);
            if (end == p || (i < 3 && *end != ',') || v[i] < -10000 || v[i] > 10000)
                return -1;
            p = end + (i < 3 ? 1 : 0);
        }
        contacts[n].slot = (int)v[0];
        contacts[n].down = v[1] != 0;
        contacts[n].x = (int)v[2];
        contacts[n].y = (int)v[3];
        n++;
        if (*p == ';')
            p++;
        else if (*p != '\0' && *p != ' ' && *p != '&')
            return -1;
    }
    return n;
}

static void live_touch(const char *query, long now)
{
    struct syncplay_touch_contact contacts[SYNCPLAY_TOUCH_SLOTS];
    uint8_t report[SYNCPLAY_TOUCH_REPORT], body[256];
    int n = live_touch_parse(query, contacts);
    size_t size;

    live.touches++;
    if (n < 0) {
        live.bad_touches++;
        return;
    }
    syncplay_airplay_touch_report(contacts, (unsigned)n, 800, 480, report);
    size = syncplay_airplay_hid_command(SYNCPLAY_TOUCH_UUID, report, sizeof(report), body,
                                        sizeof(body));
    if (size == 0 || event_command(body, size, now) != 0) {
        live.report_failures++;
        return;
    }
    live.reports_sent++;
    if (live.first_touch_ms == 0) {
        live.first_touch_ms = now;
        printf("airplay_touch=first_report_sent t_ms=%ld\n", now);
        checkpoint("airplay_touch");
    }
}

/* Revision 46: one contact from the full-screen player. */
static void player_touch(int down, int x, int y, long now)
{
    struct syncplay_touch_contact contact;
    uint8_t report[SYNCPLAY_TOUCH_REPORT], body[256];
    size_t size;

    if (x < 0 || x > 800 || y < 0 || y > 480)
        return;
    contact.slot = 0;
    contact.down = down != 0;
    contact.x = x;
    contact.y = y;
    live.touches++;
    player.touches++;
    syncplay_airplay_touch_report(&contact, 1, 800, 480, report);
    size = syncplay_airplay_hid_command(SYNCPLAY_TOUCH_UUID, report, sizeof(report), body,
                                        sizeof(body));
    if (size == 0 || event_command(body, size, now) != 0) {
        live.report_failures++;
        return;
    }
    live.reports_sent++;
    if (live.first_touch_ms == 0) {
        live.first_touch_ms = now;
        printf("airplay_touch=first_report_sent source:player t_ms=%ld\n", now);
        checkpoint("airplay_touch");
    }
}

static int live_answer_text(struct live_client *c, const char *status, const char *body)
{
    int n = snprintf((char *)c->answer, sizeof(c->answer),
                     "HTTP/1.0 %s\r\nContent-Type: text/plain\r\nCache-Control: no-cache\r\n"
                     "Content-Length: %lu\r\nConnection: close\r\n\r\n%s",
                     status, (unsigned long)strlen(body), body);

    if (n <= 0 || (size_t)n >= sizeof(c->answer))
        return -1;
    c->head = 0;
    c->tail = (size_t)n;
    c->state = 2;
    return 0;
}

/* Copy the printable part of a header value for the report. */
static void live_clean(const char *from, size_t length, char *out, size_t capacity)
{
    size_t i, j = 0;

    for (i = 0; i < length && j + 1 < capacity; i++) {
        char ch = from[i];

        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
            strchr(" ./_()-;:,+", ch) != NULL)
            out[j++] = ch == ' ' ? '_' : ch;
    }
    out[j] = '\0';
    if (j == 0 && capacity > 4)
        strcpy(out, "none");
}

static const char *live_header(const char *request, const char *name, size_t *length)
{
    const char *p = request;
    size_t n = strlen(name);

    while ((p = strstr(p, "\r\n")) != NULL) {
        p += 2;
        if (strncasecmp(p, name, n) == 0 && p[n] == ':') {
            const char *v = p + n + 1, *end;

            while (*v == ' ')
                v++;
            end = strstr(v, "\r\n");
            *length = end != NULL ? (size_t)(end - v) : strlen(v);
            return v;
        }
    }
    return NULL;
}

/* The value of key in a query string, %XX-decoded and cleaned for the
 * report. */
static void live_query_value(const char *query, const char *key, char *out, size_t capacity)
{
    size_t n = strlen(key), j = 0;
    const char *p = query;
    char raw[200];

    out[0] = '\0';
    while (p != NULL && *p != '\0' && *p != ' ') {
        if (strncmp(p, key, n) == 0 && p[n] == '=') {
            p += n + 1;
            while (*p != '\0' && *p != '&' && *p != ' ' && j + 1 < sizeof(raw)) {
                if (*p == '%' && p[1] != '\0' && p[2] != '\0') {
                    char hex[3] = { p[1], p[2], 0 };

                    raw[j++] = (char)strtol(hex, NULL, 16);
                    p += 3;
                } else {
                    raw[j++] = *p == '+' ? ' ' : *p;
                    p++;
                }
            }
            break;
        }
        p = strchr(p, '&');
        if (p != NULL)
            p++;
    }
    raw[j] = '\0';
    live_clean(raw, j, out, capacity);
}

/* Revision 31: what the app's player does (status, error, position), so a
 * stop can be explained from the report. */
static void live_app_event(const char *query, long now)
{
    char status[32], error[160], position[16], file[16], code[8];

    live.app_events++;
    if (live.app_events > LIVE_EVENTS_PRINTED)
        return;
    live_query_value(query, "s", status, sizeof(status));
    live_query_value(query, "c", code, sizeof(code));
    live_query_value(query, "e", error, sizeof(error));
    live_query_value(query, "p", position, sizeof(position));
    live_query_value(query, "f", file, sizeof(file));
    printf("airplay_app_event=n:%u status:%s code:%s position_ms:%s file:%s error:%s t_ms=%ld\n",
           live.app_events, status, code, position, file, error, now);
}

static void live_answer(struct live_client *c, long now)
{
    const char *path = strchr(c->request, ' ');

    if (strncmp(c->request, "GET ", 4) != 0 || path == NULL) {
        live.others++;
        (void)live_answer_text(c, "405 Method Not Allowed", "");
        return;
    }
    path++;
    if (strncmp(path, "/event?", 7) == 0) {
        live_app_event(path + 7, now);
        (void)live_answer_text(c, "200 OK", "ok\n");
        return;
    }
    if (strncmp(path, "/view?", 6) == 0) {
        live_view(path + 6, now);
        (void)live_answer_text(c, "200 OK", "ok\n");
        return;
    }
    if (strncmp(path, "/touch?", 7) == 0) {
        live_touch(path + 7, now);
        (void)live_answer_text(c, "200 OK", "ok\n");
        return;
    }
    if (strncmp(path, "/start ", 7) == 0 || strncmp(path, "/start?", 7) == 0) {
        char agent[100];
        size_t length = 0;
        const char *value = live_header(c->request, "User-Agent", &length);

        live.starts++;
        if (!live.start_reported) {
            live.start_reported = 1;
            live.first_start_ms = now;
            live_clean(value != NULL ? value : "", value != NULL ? length : 0, agent,
                       sizeof(agent));
            printf("airplay_live_start=first user_agent:%s t_ms=%ld\n", agent, now);
            checkpoint("airplay_live_start");
        }
        /* Revision 32: ask for a key frame, begin the file at it, and answer
         * once it holds SYNCPLAY_LIVE_READY_MS of content (live_start_wait). */
        live.start_waits++;
        c->wait_after = live.file_number;
        c->state = 3;
        if (!live.start_pending) {
            live.start_pending = 1;
            live.start_pending_ms = now;
            live_keyframe(now);
        }
        return;
    }
    live.others++;
    (void)live_answer_text(c, "404 Not Found", "");
}

/* Revision 32: a /start waiting for its file. */
static void live_start_wait(struct live_client *c, long now)
{
    char body[sizeof(live.file_path) + 16];

    if (live.file != NULL && live.file_number > c->wait_after &&
        now - live.file_base_ms >= SYNCPLAY_LIVE_READY_MS) {
        video_info(airplay_video.record_result != NULL ? airplay_video.record_result :
                   airplay_video.recording ? "recording" : "waiting");
        snprintf(body, sizeof(body), "file=%s\n", live.file_path);
        c->opened_ms = now;
        (void)live_answer_text(c, "200 OK", body);
        return;
    }
    if (now - c->opened_ms > LIVE_START_WAIT_MS ||
        (live.file_number > c->wait_after && live.file == NULL) ||
        (!live.start_pending && live.file_number <= c->wait_after)) {
        live.start_timeouts++;
        c->opened_ms = now;
        (void)live_answer_text(c, "503 Service Unavailable", "file=\n");
    }
}

static void live_listen(long now)
{
    struct sockaddr_in address;
    int one = 1, fd;

    if (live.listening || live.ended || live.listen_fd == -2)
        return;
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        printf("airplay_live_http=unavailable reason:socket errno:%d t_ms=%ld\n", errno, now);
        live.listen_fd = -2;
        return;
    }
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons(SYNCPLAY_LIVE_PORT);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&address, sizeof(address)) != 0 || listen(fd, 8) != 0 ||
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK) == -1) {
        printf("airplay_live_http=unavailable reason:bind errno:%d t_ms=%ld\n", errno, now);
        close(fd);
        live.listen_fd = -2;
        return;
    }
    live.listen_fd = fd;
    live.listening = 1;
    printf("airplay_live_http=listening port:%d serves:control t_ms=%ld\n", SYNCPLAY_LIVE_PORT,
           now);
}

static void live_close(struct live_client *c)
{
    if (c->state == 0)
        return;
    close(c->fd);
    c->fd = -1;
    c->state = 0;
}

static void live_end(long now, const char *why)
{
    unsigned i;

    if (live.ended)
        return;
    live.ended = 1;
    for (i = 0; i < LIVE_CLIENTS; i++)
        live_close(&live.client[i]);
    if (live.listen_fd >= 0)
        close(live.listen_fd);
    live.listen_fd = -2;
    if (live.file != NULL)
        live_file_close("closed");
    player_end(now);
    if (live.until_ms != 0)
        printf("airplay_live=ended reason:%s t_ms=%ld\n", why, now);
    if (strcmp(live.state, "none") != 0)
        live_set_state("ended");
}

/* Every pass: accept, read requests, answer. */
static void live_tick(long now)
{
    unsigned i;

    if (live.ended)
        return;
    if (live.until_ms != 0 && now >= live.until_ms) {
        live_end(now, "time");
        airplay_finish(now);
        return;
    }
    if (always_on && live.until_ms != 0) {
        const char *why = NULL;

        pthread_mutex_lock(&lock);
        if (removals != always_removals_seen)
            why = "iphone_removed";
        pthread_mutex_unlock(&lock);
        if (why == NULL && now - always_alive_ms > 30000)
            why = "iphone_silent";
        if (why != NULL) {
            live_end(now, why);
            airplay_finish(now);
            return;
        }
    }
    live_file_pad(now);
    player_accept(now);
    player_check(now);
    player_flush(now);
    if (live.start_pending && now - live.start_pending_ms >= LIVE_IDR_WAIT_MS) {
        live.start_pending_ms = now;
        live.rerequests++;
        live_keyframe(now);
    }
    if (live.listening) {
        int fd;

        while ((fd = accept(live.listen_fd, NULL, NULL)) >= 0) {
            struct live_client *c = NULL;

            for (i = 0; i < LIVE_CLIENTS && c == NULL; i++)
                if (live.client[i].state == 0)
                    c = &live.client[i];
            if (c == NULL || fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK) == -1) {
                live.refused++;
                close(fd);
                continue;
            }
            memset(c, 0, sizeof(*c));
            c->fd = fd;
            c->state = 1;
            c->opened_ms = now;
            live.clients++;
        }
    }
    for (i = 0; i < LIVE_CLIENTS; i++) {
        struct live_client *c = &live.client[i];
        ssize_t got;

        if (c->state == 1) {
            got = recv(c->fd, c->request + c->request_size,
                       sizeof(c->request) - 1 - c->request_size, 0);
            if (got == 0 || (got < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
                live_close(c);
                continue;
            }
            if (got > 0)
                c->request_size += (size_t)got;
            c->request[c->request_size] = '\0';
            if (strstr(c->request, "\r\n\r\n") != NULL ||
                c->request_size == sizeof(c->request) - 1)
                live_answer(c, now);
            else if (now - c->opened_ms > LIVE_REQUEST_MS)
                live_close(c);
            continue;
        }
        if (c->state == 3)
            live_start_wait(c, now);
        if (c->state != 2)
            continue;
        while (c->head < c->tail) {
            ssize_t n = send(c->fd, c->answer + c->head, c->tail - c->head, 0);

            if (n <= 0)
                break;
            c->head += (size_t)n;
        }
        if (c->head == c->tail || now - c->opened_ms > LIVE_REQUEST_MS)
            live_close(c);
    }
}

/* The first picture opens the live window. */
static void live_begin(long now)
{
    if (live.until_ms != 0 || live.ended)
        return;
    live.until_ms = now + (long)SYNCPLAY_LIVE_SECONDS * 1000L;
    if (always_on) {
        /* Twelve hours: in practice until the iPhone leaves. */
        live.until_ms = now + 12L * 3600L * 1000L;
        alarm(0);
        pthread_mutex_lock(&lock);
        always_removals_seen = removals;
        pthread_mutex_unlock(&lock);
        always_alive_ms = now;
        printf("always_on=live t_ms=%ld\n", now);
    }
    if (airplay.extend_until < live.until_ms)
        airplay.extend_until = live.until_ms;
    /* Revision 32: padding and file size from the room in /fs/tmpfs. */
    live.free_kb = live_free_kb();
    live.pad_rate = LIVE_PAD_RATE;
    live.file_max = LIVE_FILE_MAX;
    if (live.free_kb >= 0 && live.free_kb < 16384) {
        live.pad_rate = LIVE_PAD_RATE / 2;
        live.file_max = (unsigned long)live.free_kb * 1024ul / 4;
        if (live.file_max < 524288)
            live.file_max = 524288;
    }
    printf("airplay_live_space=free_kb:%ld pad_rate:%lu file_max:%lu t_ms=%ld\n", live.free_kb,
           live.pad_rate, live.file_max, now);
    live_listen(now);
    player_listen(now);
    printf("airplay_live=open seconds:%d file:ram t_ms=%ld\n", SYNCPLAY_LIVE_SECONDS, now);
    monitor_state_detail("direct", "Open the CarPlay app");
}

/* An answer from the iPhone on the event channel (to our commands). */
static void live_command_response(const struct airplay_request *r)
{
    live.command_responses++;
    if (r->path_size == 3 && memcmp(r->path, "200", 3) == 0)
        live.command_ok++;
}

static void live_summary(void)
{
    printf("airplay_live_summary=listening:%d clients:%u refused:%u others:%u starts:%u "
           "store_frames:%u store_bytes:%lu store_overflows:%u file:%s files:%u "
           "file_frames:%lu file_catchup:%lu file_bytes:%lu padded:%lu app_events:%u "
           "start_waits:%u start_timeouts:%u rerequests:%u pad_rate:%lu\n",
           live.listening, live.clients, live.refused, live.others, live.starts,
           live.store_frames, (unsigned long)live.store_size, live.store_overflows,
           live.file_state, live.file_number, live.file_frames, live.file_catchup,
           live.file_bytes, live.padded_total, live.app_events, live.start_waits,
           live.start_timeouts, live.rerequests, live.pad_rate);
    printf("airplay_touch_summary=requests:%u bad:%u reports_sent:%u report_failures:%u "
           "keyframes:%u command_failures:%u responses:%u ok:%u first_touch_ms:%ld\n",
           live.touches, live.bad_touches, live.reports_sent, live.report_failures,
           live.keyframes, live.command_failures, live.command_responses, live.command_ok,
           live.first_touch_ms);
    printf("airplay_player_summary=enabled:%d connects:%u refused:%u frames:%u catchup:%u "
           "dropped:%u resyncs:%u asked:%u views:%u view_requests:%u closes:%u bytes:%lu\n",
           player.enabled, player.connects, player.refused, player.frames, player.catchup,
           player.dropped, player.resyncs, player.asked, player.views, live.views, player.closes,
           player.bytes);
    printf("airplay_player_touches=%u always_on:%d\n", player.touches, always_on);
}

static void video_info(const char *state)
{
    FILE *f = fopen(SYNCPLAY_VIDEO_INFO_PATH ".tmp", "w");

    if (f == NULL)
        return;
    fprintf(f, "state=%s\nframes=%u\nduration_ms=%lu\nbytes=%lu\nwidth=%d\nheight=%d\n"
               "profile=%d\nlevel=%d\nlive=%s\nlive_http=%s\nlive_port=%d\nlive_file=%s\n"
               "live_path=%s\nplayer=%s\n",
            state, airplay_video.mp4.count, syncplay_mp4_duration_ms(&airplay_video.mp4),
            (unsigned long)airplay_video.mp4.mdat_bytes, airplay_video.config.width,
            airplay_video.config.height, airplay_video.config.profile,
            airplay_video.config.level, live.state,
            live.listening && !live.ended ? "listening" : "closed", SYNCPLAY_LIVE_PORT,
            live.file_state, live.file != NULL ? live.file_path : "", player_state());
    if (fclose(f) == 0)
        (void)rename(SYNCPLAY_VIDEO_INFO_PATH ".tmp", SYNCPLAY_VIDEO_INFO_PATH);
}

/* Close the recording (at its limit, when the frames stop, or at the
 * end of the probe). */
static void video_stop(long now, const char *why)
{
    unsigned long duration;

    if (!airplay_video.recording)
        return;
    airplay_video.recording = 0;
    duration = syncplay_mp4_duration_ms(&airplay_video.mp4);
    if (syncplay_mp4_close(&airplay_video.mp4) == 0 && airplay_video.mp4.count > 0) {
        airplay_video.recorded = 1;
        airplay_video.record_result = "recorded";
        video_info("recorded");
    } else {
        airplay_video.record_result = "write_failed";
        (void)remove(SYNCPLAY_VIDEO_PATH);
        video_info("failed");
    }
    printf("airplay_video=%s frames:%u duration_ms:%lu bytes:%lu stop:%s place:ram t_ms=%ld\n",
           airplay_video.record_result, airplay_video.mp4.count, duration,
           (unsigned long)airplay_video.mp4.mdat_bytes, why, now);
    if (airplay_video.recorded)
        checkpoint("airplay_video");
}

static void on_screen_message(void *context, const struct syncplay_screen_message *m)
{
    long now = elapsed_since_start();

    (void)context;
    if (m->opcode == SYNCPLAY_SCREEN_OP_CONFIG) {
        int ok = syncplay_h264_config_parse(m->payload, m->payload_size, &airplay_video.config) ==
                     0 &&
                 airplay_video.config.avcc_size <= sizeof(airplay_video.avcc);

        printf("airplay_screen_config=%s bytes:%lu", ok ? "h264" : "unsupported",
               (unsigned long)m->payload_size);
        if (ok)
            printf(" profile:%d level:%d width:%d height:%d chroma:%d length_size:%d sps_bytes:%lu "
                   "pps_bytes:%lu",
                   airplay_video.config.profile, airplay_video.config.level,
                   airplay_video.config.width, airplay_video.config.height,
                   airplay_video.config.chroma_format, airplay_video.config.length_size,
                   (unsigned long)airplay_video.config.sps_size,
                   (unsigned long)airplay_video.config.pps_size);
        printf(" t_ms=%ld\n", now);
        if (airplay_video.config_seen++ > 0 || !ok)
            return;
        airplay_video.config_ok = 1;
        memcpy(airplay_video.avcc, airplay_video.config.avcc, airplay_video.config.avcc_size);
        /* Revision 29: the parsed SPS and PPS pointed into the message body,
         * which the next message overwrites; point them into the copy. */
        airplay_video.config.sps = airplay_video.avcc +
                                   (airplay_video.config.sps - airplay_video.config.avcc);
        airplay_video.config.pps = airplay_video.avcc +
                                   (airplay_video.config.pps - airplay_video.config.avcc);
        airplay_video.config.avcc = airplay_video.avcc;
        if (syncplay_mp4_open(&airplay_video.mp4, SYNCPLAY_VIDEO_PATH, airplay_video.avcc,
                              airplay_video.config.avcc_size, airplay_video.config.width,
                              airplay_video.config.height, airplay_video_sizes,
                              airplay_video_times, airplay_video_sync,
                              AIRPLAY_VIDEO_MAX_SAMPLES) == 0) {
            airplay_video.recording = 1;
            video_info("recording");
        } else {
            airplay_video.record_result = "open_failed";
            printf("airplay_video=open_failed t_ms=%ld\n", now);
            video_info("failed");
        }
        return;
    }
    if (m->opcode != SYNCPLAY_SCREEN_OP_FRAME)
        return;
    {
        int idr = 0;
        int nals = syncplay_h264_frame_scan(m->payload, m->payload_size,
                                            airplay_video.config_ok ?
                                                airplay_video.config.length_size : 4,
                                            &idr);

        if (nals < 1)
            airplay_video.bad_frames++;
        airplay_video.frames++;
        airplay_video.idr += (unsigned long)idr;
        airplay_video.bytes += m->payload_size;
        if (m->payload_size > airplay_video.max_frame)
            airplay_video.max_frame = m->payload_size;
        if (airplay_video.frames == 1) {
            airplay_video.first_ns = m->sender_ns;
            airplay_video.first_ms = now;
            printf("airplay_screen_first_frame=bytes:%lu nals:%d idr:%d t_ms=%ld\n",
                   (unsigned long)m->payload_size, nals, idr, now);
            checkpoint("airplay_screen_frame");
        }
        airplay_video.last_ns = m->sender_ns;
        airplay_video.last_ms = now;
        airplay.extend_until = elapsed_since_start() + AIRPLAY_SCREEN_IDLE_MS;
        if (nals >= 1) {
            live_begin(now);
            live_on_frame(m->payload, m->payload_size, idr, now);
        }
        if (!airplay_video.recording)
            return;
        if (m->sender_ns - airplay_video.first_ns >= (uint64_t)SYNCPLAY_VIDEO_SECONDS * 1000000000u)
            video_stop(now, "duration");
        else if (airplay_video.mp4.mdat_bytes + m->payload_size > AIRPLAY_VIDEO_MAX_BYTES)
            video_stop(now, "size");
        else if (airplay_video.mp4.count >= AIRPLAY_VIDEO_MAX_SAMPLES)
            video_stop(now, "samples");
        else if (nals >= 1 && syncplay_mp4_add(&airplay_video.mp4, m->payload, m->payload_size,
                                                m->sender_ns, idr) != 0)
            video_stop(now, "write");
        /* Revision 29: with the live routes open, the run lasts their time. */
        if (!airplay_video.recording && live.until_ms == 0)
            airplay_finish(now);
    }
}

static void screen_receive(const uint8_t *data, size_t size, long now)
{
    if (syncplay_screen_feed(&airplay_video.reader, data, size, on_screen_message, NULL) != 0 &&
        !airplay_video.failed_reported) {
        airplay_video.failed_reported = 1;
        printf("airplay_screen=failed reason=%s t_ms=%ld\n",
               airplay_video.reader.failed == 1 ? "too_large" : "decrypt", now);
        video_stop(now, "stream_failed");
        airplay_finish(now);
    }
}

static void screen_connected(long now)
{
    if (!airplay_video.set_up) {
        airplay_close(&airplay_screen);
        return;
    }
    airplay_video.connected = 1;
    printf("airplay_screen=connected t_ms=%ld\n", now);
    checkpoint("airplay_screen");
    airplay.extend_until = elapsed_since_start() + AIRPLAY_SESSION_LISTEN_MS;
}

/* Revision 64: CarPlay audio. With SYNCPLAY_AUDIO=1, /info declares audio
 * output in 48 kHz PCM only (DiPlay offers PCM for wired CarPlay; no AAC or
 * Opus decoder is needed). A SETUP for streams 100 (main audio: media,
 * default, alert) or 101 (alternate audio) gets a UDP data port and a
 * control port per stream (AIRPLAY_AUDIO_PORT + 2 * slot, + 1). Each data
 * datagram is one RTP packet (DiPlay AudioStream, after LIVI): a 12-byte
 * header, the ChaCha20-Poly1305 ciphertext, its 16-byte tag, then an
 * 8-byte nonce; the header's last 8 bytes are the associated data and the
 * key is the screen stream's derivation. The PCM is 16-bit big-endian; it
 * is byte-swapped and handed to the player as 'A' records: slot, channels,
 * the rate as 32-bit big-endian, then the samples (16-bit little-endian,
 * interleaved). The player mixes the streams and plays them on the ALSA
 * device the r41-r45 tone sweep found reaching the speakers. */
enum { AIRPLAY_AUDIO_PORT = 7030, AUDIO_SLOTS = 4, AUDIO_TAIL = 24, AUDIO_PAYLOAD_MAX = 4096 };
static struct audio_slot {
    int used, type, rate, channels;
    char kind[16];
    uint8_t key[32];
    unsigned long packets, bad, short_packets, bytes, dropped, control;
    long first_ms;
} audio_slots[AUDIO_SLOTS];
static unsigned audio_setups, audio_teardowns, audio_refused;

static void audio_kind(const struct syncplay_bplist_reader *reader,
                       const struct syncplay_bplist_value *entry, char *kind, size_t size)
{
    struct syncplay_bplist_value field;
    uint64_t index, i;

    snprintf(kind, size, "default");
    if (syncplay_bplist_lookup(reader, entry, "audioType", &index) != 0 ||
        syncplay_bplist_get(reader, index, &field) != 0 || field.type != 's' ||
        field.count == 0 || field.count >= size)
        return;
    for (i = 0; i < field.count; i++) {
        char c = (char)field.payload[i];

        kind[i] = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ? c : '_';
    }
    kind[field.count] = '\0';
}

/* Answers a SETUP whose streams are audio (100, 101). Returns 0 when
 * answered. */
static int audio_setup(const struct airplay_request *r, const struct syncplay_bplist_reader *reader,
                       const struct syncplay_bplist_value *streams, long now)
{
    struct syncplay_airplay_audio_answer answers[AUDIO_SLOTS];
    struct syncplay_bplist_value entry, field;
    uint64_t i, index;
    uint8_t out[256];
    unsigned count = 0;
    size_t size;

    if (!audio_enabled || !airplay_pairing.verified)
        return -1;
    for (i = 0; i < streams->count && count < AUDIO_SLOTS; i++) {
        int type, rate = 0, channels = 0, slot = -1, s;
        int64_t format = 0, id;
        char kind[16];

        if (syncplay_bplist_child(reader, streams, i, &index) != 0 ||
            syncplay_bplist_get(reader, index, &entry) != 0 || entry.type != 'd' ||
            syncplay_bplist_lookup(reader, &entry, "type", &index) != 0 ||
            syncplay_bplist_get(reader, index, &field) != 0 || field.type != 'i')
            continue;
        type = (int)field.integer;
        if (type != 100 && type != 101)
            continue;
        if (syncplay_bplist_lookup(reader, &entry, "streamConnectionID", &index) != 0 ||
            syncplay_bplist_get(reader, index, &field) != 0 || field.type != 'i')
            continue;
        id = field.integer;
        if (syncplay_bplist_lookup(reader, &entry, "audioFormat", &index) == 0 &&
            syncplay_bplist_get(reader, index, &field) == 0 && field.type == 'i')
            format = field.integer;
        audio_kind(reader, &entry, kind, sizeof(kind));
        if (!syncplay_airplay_pcm_format(format, &rate, &channels)) {
            audio_refused++;
            printf("airplay_audio_setup=refused type:%d audio_type:%s format:0x%llx t_ms=%ld\n",
                   type, kind, (unsigned long long)format, now);
            continue;
        }
        /* The same (type, audioType) replaces its stream, as DiPlay does. */
        for (s = 0; s < AUDIO_SLOTS && slot < 0; s++)
            if (audio_slots[s].used && audio_slots[s].type == type &&
                strcmp(audio_slots[s].kind, kind) == 0)
                slot = s;
        for (s = 0; s < AUDIO_SLOTS && slot < 0; s++)
            if (!audio_slots[s].used)
                slot = s;
        if (slot < 0 || syncplay_screen_key(airplay_pairing.shared, (uint64_t)id,
                                            audio_slots[slot].key) != 0) {
            audio_refused++;
            continue;
        }
        audio_slots[slot].used = 1;
        audio_slots[slot].type = type;
        audio_slots[slot].rate = rate;
        audio_slots[slot].channels = channels;
        snprintf(audio_slots[slot].kind, sizeof(audio_slots[slot].kind), "%s", kind);
        answers[count].type = type;
        answers[count].data_port = AIRPLAY_AUDIO_PORT + 2 * slot;
        answers[count].control_port = AIRPLAY_AUDIO_PORT + 2 * slot + 1;
        answers[count].connection_id = id;
        count++;
        audio_setups++;
        printf("airplay_audio_setup=accepted slot:%d type:%d audio_type:%s rate:%d channels:%d "
               "data_port:%d t_ms=%ld\n", slot, type, kind, rate, channels,
               AIRPLAY_AUDIO_PORT + 2 * slot, now);
        if (audio_setups == 1)
            checkpoint("airplay_audio_setup");
    }
    if (count == 0)
        return -1;
    size = syncplay_airplay_setup_audio_plist(answers, count, out, sizeof(out));
    if (size == 0)
        return -1;
    airplay_respond(&airplay, r, "application/x-apple-binary-plist", out, size, now);
    airplay.extend_until = elapsed_since_start() + AIRPLAY_SESSION_LISTEN_MS;
    return 0;
}

/* A TEARDOWN naming audio streams frees their slots (the reply stays the
 * plain 200 every other request gets). */
static void audio_teardown(const struct airplay_request *r, long now)
{
    struct syncplay_bplist_reader reader;
    struct syncplay_bplist_value root, streams, entry, field;
    uint64_t i, index;
    int s;

    if (!audio_enabled || syncplay_bplist_open(&reader, r->body, r->body_size) != 0 ||
        syncplay_bplist_get(&reader, reader.top, &root) != 0 || root.type != 'd' ||
        syncplay_bplist_lookup(&reader, &root, "streams", &index) != 0 ||
        syncplay_bplist_get(&reader, index, &streams) != 0 || streams.type != 'a')
        return;
    for (i = 0; i < streams.count; i++) {
        char kind[16];
        int type;

        if (syncplay_bplist_child(&reader, &streams, i, &index) != 0 ||
            syncplay_bplist_get(&reader, index, &entry) != 0 || entry.type != 'd' ||
            syncplay_bplist_lookup(&reader, &entry, "type", &index) != 0 ||
            syncplay_bplist_get(&reader, index, &field) != 0 || field.type != 'i')
            continue;
        type = (int)field.integer;
        audio_kind(&reader, &entry, kind, sizeof(kind));
        for (s = 0; s < AUDIO_SLOTS; s++) {
            if (audio_slots[s].used && audio_slots[s].type == type &&
                strcmp(audio_slots[s].kind, kind) == 0) {
                audio_slots[s].used = 0;
                OPENSSL_cleanse(audio_slots[s].key, sizeof(audio_slots[s].key));
                audio_teardowns++;
                printf("airplay_audio_teardown=slot:%d type:%d audio_type:%s packets:%lu t_ms=%ld\n",
                       s, type, kind, audio_slots[s].packets, now);
            }
        }
    }
}

static void audio_source_attach(void);

static void audio_on_datagram(const uint8_t *frame, size_t size)
{
    static uint8_t record[6 + AUDIO_PAYLOAD_MAX];
    struct syncplay_udp6_datagram in;
    struct audio_slot *a;
    uint8_t nonce[12];
    size_t sealed, i;
    int slot;

    if (syncplay_udp6_parse(frame, size, &in) != 0)
        return;
    slot = (in.destination_port - AIRPLAY_AUDIO_PORT) / 2;
    if (slot < 0 || slot >= AUDIO_SLOTS)
        return;
    a = &audio_slots[slot];
    if ((in.destination_port - AIRPLAY_AUDIO_PORT) % 2 == 1) {
        a->control++;
        return;
    }
    if (!a->used)
        return;
    if (in.payload_size < 12 + AUDIO_TAIL || in.payload_size - 12 - AUDIO_TAIL > AUDIO_PAYLOAD_MAX) {
        a->short_packets++;
        return;
    }
    sealed = in.payload_size - 12 - AUDIO_TAIL;
    memset(nonce, 0, 4);
    memcpy(nonce + 4, in.payload + in.payload_size - 8, 8);
    if (syncplay_aead_open(a->key, nonce, in.payload + 4, 8, in.payload + 12, sealed,
                           in.payload + 12 + sealed, record + 6) != 0) {
        a->bad++;
        if (a->bad == 1)
            printf("airplay_audio=decrypt_failed slot:%d t_ms=%ld\n", slot, elapsed_since_start());
        return;
    }
    a->packets++;
    a->bytes += sealed;
    if (a->packets == 1) {
        a->first_ms = elapsed_since_start();
        printf("airplay_audio=first_packet slot:%d type:%d audio_type:%s bytes:%lu t_ms=%ld\n",
               slot, a->type, a->kind, (unsigned long)sealed, a->first_ms);
        checkpoint("airplay_audio");
        audio_source_attach();
    }
    for (i = 0; i + 1 < sealed; i += 2) {
        uint8_t t = record[6 + i];

        record[6 + i] = record[6 + i + 1];
        record[6 + i + 1] = t;
    }
    record[0] = (uint8_t)slot;
    record[1] = (uint8_t)a->channels;
    record[2] = (uint8_t)(a->rate >> 24);
    record[3] = (uint8_t)(a->rate >> 16);
    record[4] = (uint8_t)(a->rate >> 8);
    record[5] = (uint8_t)a->rate;
    if (player_enqueue('A', record, 6 + (sealed & ~(size_t)1), elapsed_since_start()) != 0)
        a->dropped++;
}

/* Revision 66: CarPlay as a SYNC audio source. FMods Tools 3.3 and later
 * carry srcvirtutility, which gives Custom Apps their sound by attaching a
 * virtual source; SYNCPLAY_AUDIO_SOURCE names it (set by the wrapper only
 * when the tool exists and audio is on). The first audio packet of a session
 * attaches it in the background, so the receive loop never waits; the end of
 * the session detaches it. The flag file tells the wrapper to detach after a
 * probe that did not reach its end. Only plain absolute paths are accepted. */
#define AUDIO_SOURCE_FLAG "/fs/tmpfs/syncplay-audio-source"
static int audio_source_requested;

static const char *audio_source_tool(void)
{
    const char *tool = getenv("SYNCPLAY_AUDIO_SOURCE");
    size_t i;

    if (tool == NULL || tool[0] != '/' || strlen(tool) > 200)
        return NULL;
    for (i = 0; tool[i] != '\0'; i++) {
        char c = tool[i];

        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '/' || c == '.' || c == '_' || c == '-'))
            return NULL;
    }
    return tool;
}

static void audio_source_attach(void)
{
    const char *tool;
    char command[512];
    int status;

    if (audio_source_requested)
        return;
    audio_source_requested = 1;
    tool = audio_source_tool();
    if (tool == NULL) {
        printf("audio_source=off t_ms=%ld\n", elapsed_since_start());
        return;
    }
    snprintf(command, sizeof(command), "(%s attach && : > %s) >/dev/null 2>&1 &", tool,
             AUDIO_SOURCE_FLAG);
    fflush(stdout);
    status = system(command);
    printf("audio_source=attach_requested status=%d t_ms=%ld\n", status, elapsed_since_start());
}

static void audio_source_detach(void)
{
    const char *tool = audio_source_tool();
    char command[512];
    int status;

    if (!audio_source_requested || tool == NULL)
        return;
    snprintf(command, sizeof(command), "%s detach >/dev/null 2>&1; rm -f %s", tool,
             AUDIO_SOURCE_FLAG);
    fflush(stdout);
    status = system(command);
    audio_source_requested = 0;
    printf("audio_source=detached status=%d t_ms=%ld\n", status, elapsed_since_start());
}

static void audio_summary(void)
{
    int s;

    printf("airplay_audio_summary=enabled:%d setups:%u teardowns:%u refused:%u\n", audio_enabled,
           audio_setups, audio_teardowns, audio_refused);
    for (s = 0; s < AUDIO_SLOTS; s++) {
        const struct audio_slot *a = &audio_slots[s];

        if (a->type == 0)
            continue;
        printf("airplay_audio_slot=%d type:%d audio_type:%s rate:%d channels:%d packets:%lu "
               "bytes:%lu bad:%lu short:%lu dropped:%lu control:%lu\n", s, a->type, a->kind,
               a->rate, a->channels, a->packets, a->bytes, a->bad, a->short_packets, a->dropped,
               a->control);
    }
}

/* Revision 28: the stream SETUP. A type 110 entry (the main screen) with
 * its streamConnectionID is accepted on AIRPLAY_SCREEN_PORT, with the key
 * DiPlay derives (CarPlayMediaEngine.onScreen); other stream types are
 * left out of the answer. Returns 0 when answered. */
static int screen_setup(const struct airplay_request *r, const struct syncplay_bplist_reader *reader,
                        const struct syncplay_bplist_value *streams, long now)
{
    static const int types[1] = { 110 }, ports[1] = { AIRPLAY_SCREEN_PORT };
    struct syncplay_bplist_value entry, field;
    uint64_t i, index;
    uint8_t key[32], out[128];
    size_t size;

    for (i = 0; i < streams->count; i++) {
        uint64_t id;

        if (syncplay_bplist_child(reader, streams, i, &index) != 0 ||
            syncplay_bplist_get(reader, index, &entry) != 0 || entry.type != 'd' ||
            syncplay_bplist_lookup(reader, &entry, "type", &index) != 0 ||
            syncplay_bplist_get(reader, index, &field) != 0 || field.integer != 110 ||
            syncplay_bplist_lookup(reader, &entry, "streamConnectionID", &index) != 0 ||
            syncplay_bplist_get(reader, index, &field) != 0 || field.type != 'i')
            continue;
        id = (uint64_t)field.integer;
        if (airplay_video.set_up || !airplay_pairing.verified ||
            syncplay_screen_key(airplay_pairing.shared, id, key) != 0)
            return -1;
        size = syncplay_airplay_setup_streams_plist(types, ports, 1, out, sizeof(out));
        if (size == 0)
            return -1;
        syncplay_screen_reader_init(&airplay_video.reader, key, airplay_screen_body,
                                    sizeof(airplay_screen_body));
        OPENSSL_cleanse(key, sizeof(key));
        airplay_video.set_up = 1;
        (void)remove(SYNCPLAY_VIDEO_PATH);
        video_info("waiting");
        printf("airplay_setup_streams=answered types:110 data_port=%d t_ms=%ld\n",
               AIRPLAY_SCREEN_PORT, now);
        airplay_respond(&airplay, r, "application/x-apple-binary-plist", out, size, now);
        airplay.extend_until = elapsed_since_start() + AIRPLAY_SESSION_LISTEN_MS;
        return 0;
    }
    return -1;
}

/* Revision 27: the session SETUP (no "streams") is answered as DiPlay's
 * handleSetup does: our timing and event ports and the enabled features;
 * the iPhone's timingPort starts our timing requests. A SETUP with
 * streams is reported (by the plist printer) and not answered: the run
 * ends 3 s later. */
static void airplay_setup(const struct airplay_request *r, long now)
{
    static uint8_t out[256];
    struct syncplay_bplist_reader reader;
    struct syncplay_bplist_value root, v;
    uint64_t index;
    long peer_timing = 0;
    int keep_alive = 0;
    size_t size;

    airplay.setups++;
    if (airplay.setups == 1)
        checkpoint("airplay_setup");
    if (syncplay_bplist_open(&reader, r->body, r->body_size) != 0 ||
        syncplay_bplist_get(&reader, reader.top, &root) != 0 || root.type != 'd') {
        printf("airplay_setup=unreadable t_ms=%ld\n", now);
        airplay_respond(&airplay, r, NULL, NULL, 0, now);
        airplay_finish(now);
        return;
    }
    if (syncplay_bplist_lookup(&reader, &root, "streams", &index) == 0) {
        airplay.stream_setups++;
        printf("airplay_setup_streams=received t_ms=%ld\n", now);
        if (airplay.stream_setups == 1)
            checkpoint("airplay_stream_setup");
        if (syncplay_bplist_get(&reader, index, &v) == 0 && v.type == 'a' &&
            (screen_setup(r, &reader, &v, now) == 0 || audio_setup(r, &reader, &v, now) == 0))
            return;
        airplay.unanswered++;
        airplay_finish(now);
        return;
    }
    if (syncplay_bplist_lookup(&reader, &root, "timingPort", &index) == 0 &&
        syncplay_bplist_get(&reader, index, &v) == 0 && v.type == 'i' && v.integer > 0 &&
        v.integer <= 0xffff)
        peer_timing = (long)v.integer;
    if (syncplay_bplist_lookup(&reader, &root, "keepAliveLowPower", &index) == 0 &&
        syncplay_bplist_get(&reader, index, &v) == 0 && (v.type == 'b' || v.type == 'i') &&
        v.integer != 0)
        keep_alive = 1;
    size = syncplay_airplay_setup_session_plist(AIRPLAY_TIMING_PORT, AIRPLAY_EVENT_PORT,
                                                keep_alive ? AIRPLAY_KEEPALIVE_PORT : 0, out,
                                                sizeof(out));
    if (size == 0) {
        printf("airplay_setup_session=failed t_ms=%ld\n", now);
        airplay_respond(&airplay, r, NULL, NULL, 0, now);
        airplay_finish(now);
        return;
    }
    if (peer_timing > 0 && airplay_timing.peer_port == 0) {
        airplay_timing.peer_port = (uint16_t)peer_timing;
        airplay_timing.next_request_ms = now;
    }
    airplay.session_setups++;
    printf("airplay_setup_session=answered bytes=%lu timing_port=%d event_port=%d keep_alive=%s "
           "peer_timing=%s features=iAPChannel,viewAreas t_ms=%ld\n",
           (unsigned long)size, AIRPLAY_TIMING_PORT, AIRPLAY_EVENT_PORT,
           keep_alive ? "offered" : "no", peer_timing > 0 ? "yes" : "no", now);
    airplay_respond(&airplay, r, "application/x-apple-binary-plist", out, size, now);
    if (airplay.session_setups == 1)
        checkpoint("airplay_setup_session");
    airplay.extend_until = elapsed_since_start() + AIRPLAY_SESSION_LISTEN_MS;
}

static void airplay_handle(struct airplay_request *r, long now)
{
    request_cseq(r);
    airplay.requests++;
    if (airplay.requests == 1) {
        airplay_print_request(&airplay, "airplay_request", r, now);
        checkpoint("airplay_request");
    }
    if (airplay.encrypted) {
        airplay.encrypted_requests++;
        if (airplay.reported < AIRPLAY_MAX_REPORTED) {
            airplay.reported++;
            airplay_print_request(&airplay, "airplay_control_request", r, now);
            airplay_print_plist("airplay_control_request", r);
            if (airplay.reported == 1)
                checkpoint("airplay_control_request");
        }
        if (path_ends(r, "/auth-setup") && method_is(r, "POST")) {
            airplay_auth_setup(r, now);
        } else if (path_ends(r, "/info") && method_is(r, "GET")) {
            airplay_info(r, now);
        } else if (method_is(r, "SETUP")) {
            airplay_setup(r, now);
        } else if (airplay.session_setups > 0) {
            /* As DiPlay: once the session is set up, the other requests
             * (RECORD, SET_PARAMETER, /feedback, ...) get 200. */
            airplay.other_answered++;
            if (method_is(r, "TEARDOWN"))
                audio_teardown(r, now);
            airplay_respond(&airplay, r, "", NULL, 0, now);
            airplay.extend_until = elapsed_since_start() + AIRPLAY_SESSION_LISTEN_MS;
        } else {
            /* Before the session SETUP, a request this probe cannot answer
             * ends the run 3 s later. */
            airplay.unanswered++;
            airplay_finish(now);
        }
        return;
    }
    if (r->path_size >= 11 && memcmp(r->path + r->path_size - 11, "/pair-setup", 11) == 0) {
        airplay_pairing_step(r, 0, now);
    } else if (r->path_size >= 12 &&
               memcmp(r->path + r->path_size - 12, "/pair-verify", 12) == 0) {
        airplay_pairing_step(r, 1, now);
    } else {
        if (airplay.reported < AIRPLAY_MAX_REPORTED) {
            airplay.reported++;
            airplay_print_request(&airplay, "airplay_unanswered_request", r, now);
        }
        airplay.unanswered++;
        airplay_finish(now);
    }
}

/* Revision 27: the event channel. The iPhone connects to eventPort after
 * the session SETUP; everything on it is encrypted with the event keys
 * (DiPlay acceptEvent), and its requests get 200 (runEventRead). */
static void event_connected(long now)
{
    uint8_t read_key[32], write_key[32];

    if (syncplay_pairing_event_keys(&airplay_pairing, read_key, write_key) != 0) {
        printf("airplay_event=no_keys t_ms=%ld\n", now);
        airplay_close(&airplay_event);
        return;
    }
    syncplay_control_cipher_init(&airplay_event.cipher, read_key, write_key);
    OPENSSL_cleanse(read_key, sizeof(read_key));
    OPENSSL_cleanse(write_key, sizeof(write_key));
    airplay_event.encrypted = 1;
    printf("airplay_event=connected t_ms=%ld\n", now);
    checkpoint("airplay_event");
    airplay.extend_until = elapsed_since_start() + AIRPLAY_SESSION_LISTEN_MS;
}

static void event_handle(struct airplay_request *r, long now)
{
    /* Answers to our commands (revision 30: touch reports, key frames) are
     * counted, not answered. */
    if (r->method_size >= 5 && memcmp(r->method, "RTSP/", 5) == 0) {
        live_command_response(r);
        return;
    }
    request_cseq(r);
    airplay_event.requests++;
    if (airplay_event.reported < AIRPLAY_MAX_REPORTED) {
        airplay_event.reported++;
        airplay_print_request(&airplay_event, "airplay_event_request", r, now);
        airplay_print_plist("airplay_event_request", r);
    }
    airplay_respond(&airplay_event, r, "", NULL, 0, now);
    airplay.extend_until = elapsed_since_start() + AIRPLAY_SESSION_LISTEN_MS;
}

/* Take whole RTSP requests out of rx. */
static void airplay_process(struct airplay_conn *c, long now)
{
    for (;;) {
        struct airplay_request r;
        const char *text = (const char *)c->rx, *line_end, *space1, *space2, *v;
        size_t i, head = 0, total;
        long n;

        for (i = 0; i + 3 < c->rx_size; i++) {
            if (memcmp(c->rx + i, "\r\n\r\n", 4) == 0) {
                head = i + 4;
                break;
            }
        }
        if (head == 0) {
            if (c->rx_size == sizeof(c->rx)) {
                c->bad_messages++;
                c->rx_size = 0;
            }
            return;
        }
        memset(&r, 0, sizeof(r));
        r.head = text;
        r.head_size = head - 2;
        r.content_length = 0;
        if ((n = header_value(&r, "Content-Length", &v)) > 0)
            r.content_length = strtol(v, NULL, 10);
        if (r.content_length < 0 || (size_t)r.content_length > sizeof(c->rx) - head) {
            c->bad_messages++;
            c->rx_size = 0;
            airplay_finish(now);
            return;
        }
        total = head + (size_t)r.content_length;
        if (c->rx_size < total)
            return;
        line_end = memchr(text, '\r', head);
        space1 = memchr(text, ' ', (size_t)(line_end - text));
        space2 = space1 != NULL ? memchr(space1 + 1, ' ', (size_t)(line_end - space1 - 1)) : NULL;
        if (space1 == NULL || space2 == NULL) {
            c->bad_messages++;
        } else {
            r.method = text;
            r.method_size = (size_t)(space1 - text);
            r.path = space1 + 1;
            r.path_size = (size_t)(space2 - space1 - 1);
            r.protocol = space2 + 1;
            r.protocol_size = (size_t)(line_end - space2 - 1);
            r.body = c->rx + head;
            r.body_size = (size_t)r.content_length;
            if (c == &airplay)
                airplay_handle(&r, now);
            else
                event_handle(&r, now);
        }
        memmove(c->rx, c->rx + total, c->rx_size - total);
        c->rx_size -= total;
    }
}

/* In-order payload: decrypt when the channel is encrypted, then parse. */
static void airplay_receive(struct airplay_conn *c, const uint8_t *data, size_t size,
                            long now)
{
    if (c == &airplay_screen) {
        screen_receive(data, size, now);
        return;
    }
    if (!c->encrypted) {
        size_t room = sizeof(c->rx) - c->rx_size, take = size < room ? size : room;

        memcpy(c->rx + c->rx_size, data, take);
        c->rx_size += take;
    } else {
        size_t room = sizeof(c->crx) - c->crx_size, take = size < room ? size : room;
        size_t plain = 0;
        long used;

        memcpy(c->crx + c->crx_size, data, take);
        c->crx_size += take;
        used = syncplay_control_decrypt(&c->cipher, c->crx, c->crx_size,
                                        c->rx + c->rx_size,
                                        sizeof(c->rx) - c->rx_size, &plain);
        if (used < 0) {
            if (c->decrypt_failures++ == 0)
                printf("%s=decrypt_failed t_ms=%ld\n",
                       c == &airplay ? "airplay_control" : "airplay_event", now);
            c->crx_size = 0;
            airplay_finish(now);
            return;
        }
        memmove(c->crx, c->crx + used, c->crx_size - (size_t)used);
        c->crx_size -= (size_t)used;
        c->rx_size += plain;
    }
    airplay_process(c, now);
}

/* Revision 43: segments of the screen connection that arrive ahead of a
 * gap are kept, not dropped. r42 lost a USB read about every 2.5 s; each
 * loss left a gap, every later segment was thrown away, and the iPhone had
 * to resend all of them (the stutter). Now one resend of the missing
 * segment fills the gap and the kept data follows at once, acknowledged
 * together. Only the screen connection (the others carry little). */
enum { SCREEN_OOO_SEGMENTS = 128, SCREEN_OOO_POOL = 131072, SCREEN_OOO_AHEAD = 1048576 };
static struct {
    struct {
        uint32_t sequence, at, size;
    } segment[SCREEN_OOO_SEGMENTS];
    unsigned count;
    size_t used;
    uint8_t pool[SCREEN_OOO_POOL];
    unsigned long queued, filled, delivered_bytes, dropped, duplicates, max_count;
} screen_ooo;

static void screen_ooo_remove(unsigned i)
{
    screen_ooo.segment[i] = screen_ooo.segment[--screen_ooo.count];
    if (screen_ooo.count == 0)
        screen_ooo.used = 0;
}

static void screen_ooo_store(uint32_t next, uint32_t sequence, const uint8_t *data, size_t size)
{
    unsigned i;

    if (size == 0 || (int32_t)(sequence + (uint32_t)size - next) <= 0) {
        screen_ooo.duplicates++; /* all of it already received */
        return;
    }
    if ((int32_t)(sequence - next) > SCREEN_OOO_AHEAD) {
        screen_ooo.dropped++;
        return;
    }
    for (i = 0; i < screen_ooo.count; i++)
        if (screen_ooo.segment[i].sequence == sequence && screen_ooo.segment[i].size >= size) {
            screen_ooo.duplicates++;
            return;
        }
    if (screen_ooo.count >= SCREEN_OOO_SEGMENTS || size > 65536 ||
        size > SCREEN_OOO_POOL - screen_ooo.used) {
        screen_ooo.dropped++;
        return;
    }
    memcpy(screen_ooo.pool + screen_ooo.used, data, size);
    screen_ooo.segment[screen_ooo.count].sequence = sequence;
    screen_ooo.segment[screen_ooo.count].at = (uint32_t)screen_ooo.used;
    screen_ooo.segment[screen_ooo.count].size = (uint32_t)size;
    screen_ooo.count++;
    screen_ooo.used += size;
    screen_ooo.queued++;
    if (screen_ooo.count > screen_ooo.max_count)
        screen_ooo.max_count = screen_ooo.count;
}

/* Hand over every kept segment that now continues the stream, in order. */
static void screen_ooo_drain(struct airplay_conn *c, long now)
{
    for (;;) {
        unsigned i;
        int moved = 0;

        for (i = 0; i < screen_ooo.count; i++) {
            uint32_t sequence = screen_ooo.segment[i].sequence, size = screen_ooo.segment[i].size;
            uint32_t skip;

            if ((int32_t)(sequence + size - c->peer.next) <= 0) {
                screen_ooo_remove(i); /* already covered */
                moved = 1;
                break;
            }
            if ((int32_t)(sequence - c->peer.next) > 0)
                continue;
            skip = c->peer.next - sequence;
            c->peer.next += size - skip;
            c->data_segments++;
            c->bytes_in += size - skip;
            screen_ooo.filled++;
            screen_ooo.delivered_bytes += size - skip;
            {
                /* Copy out first: the receive may not touch the pool, but
                 * removing the entry can reset it. */
                static uint8_t chunk[65536];
                uint32_t n = size - skip;

                if (n > sizeof(chunk))
                    n = sizeof(chunk);
                memcpy(chunk, screen_ooo.pool + screen_ooo.segment[i].at + skip, n);
                screen_ooo_remove(i);
                airplay_receive(c, chunk, n, now);
            }
            moved = 1;
            break;
        }
        if (!moved)
            return;
    }
}

static void airplay_on_segment(struct airplay_conn *c, const uint8_t *frame, size_t size)
{
    struct syncplay_tcp6_segment in;
    long now = elapsed_since_start();
    int accepted = 0;

    if (syncplay_tcp6_parse(frame, size, &in) != 0 || in.destination_port != c->port)
        return;
    if (in.flags & SYNCPLAY_TCP6_RST) {
        if (c->state != 0 && in.source_port == c->peer.port) {
            c->resets++;
            c->state = 3;
            printf("%s=reset_by_peer t_ms=%ld\n", c->name, now);
            airplay_finish(now);
        }
        return;
    }
    if ((in.flags & (SYNCPLAY_TCP6_SYN | SYNCPLAY_TCP6_ACK)) == SYNCPLAY_TCP6_SYN) {
        unsigned char isn[4];

        c->syns++;
        if (c->state == 2 && in.source_port != c->peer.port) {
            /* One connection at a time: refuse a second one. */
            struct airplay_peer other;

            memcpy(other.mac, in.source_mac, 6);
            memcpy(other.ip, in.source, 16);
            other.port = in.source_port;
            other.next = in.sequence + 1;
            airplay_send_to(c, &other, SYNCPLAY_TCP6_RST | SYNCPLAY_TCP6_ACK, 0, NULL, 0, 0);
            c->refused++;
            return;
        }
        if (c->state == 1 && in.source_port == c->peer.port &&
            in.sequence + 1 == c->peer.next) {
            /* A retransmitted SYN: send the same SYN-ACK again. */
            airplay_send(c, SYNCPLAY_TCP6_SYN | SYNCPLAY_TCP6_ACK, c->our_next - 1, NULL, 0,
                         AIRPLAY_MSS);
            c->syn_acks++;
            return;
        }
        if (RAND_bytes(isn, sizeof(isn)) != 1)
            memset(isn, 0x5a, sizeof(isn));
        memcpy(c->peer.mac, in.source_mac, 6);
        memcpy(c->peer.ip, in.source, 16);
        c->peer.port = in.source_port;
        c->peer.next = in.sequence + 1;
        c->our_next = (((uint32_t)isn[0] << 24) | ((uint32_t)isn[1] << 16) |
                            ((uint32_t)isn[2] << 8) | isn[3]) + 1;
        c->our_una = c->our_next;
        c->rx_size = c->crx_size = c->tx_size = 0;
        c->encrypted = 0;
        c->state = 1;
        airplay_send(c, SYNCPLAY_TCP6_SYN | SYNCPLAY_TCP6_ACK, c->our_next - 1, NULL, 0,
                     AIRPLAY_MSS);
        c->syn_acks++;
        if (c->syn_acks == 1)
            printf("%s=syn_ack_sent t_ms=%ld\n", c->name, now);
        return;
    }
    if (c->state == 0 || c->state == 3 || in.source_port != c->peer.port)
        return;
    if (c->state == 1) {
        if (!(in.flags & SYNCPLAY_TCP6_ACK) || in.acknowledgement != c->our_next)
            return;
        c->state = 2;
        if (c->established_ms == 0) {
            c->established_ms = now;
            printf("%s=established t_ms=%ld\n", c->name, now);
            if (c == &airplay)
                checkpoint("airplay_tcp_established");
            else if (c == &airplay_event)
                event_connected(now);
            else
                screen_connected(now);
        }
    }
    if (in.flags & SYNCPLAY_TCP6_ACK) {
        uint32_t acked = in.acknowledgement - c->our_una;

        if (acked > 0 && acked <= c->tx_size) {
            memmove(c->tx, c->tx + acked, c->tx_size - acked);
            c->tx_size -= acked;
            c->our_una = in.acknowledgement;
            c->tx_resends = 0;
            c->tx_sent_ms = now;
        }
    }
    if (in.payload_size > 0) {
        if (in.sequence != c->peer.next) {
            c->out_of_order++;
            if (c == &airplay_screen && c->state == 2)
                screen_ooo_store(c->peer.next, in.sequence, in.payload, in.payload_size);
        } else {
            c->peer.next += (uint32_t)in.payload_size;
            c->data_segments++;
            c->bytes_in += in.payload_size;
            accepted = 1;
        }
    }
    /* Revision 43: on the screen connection, hand over this segment and
     * whatever kept data now follows it before acknowledging, so the one
     * acknowledgement covers all of it. */
    if (c == &airplay_screen && c->state == 2 && screen_ooo.count > 0) {
        if (accepted) {
            airplay_receive(c, in.payload, in.payload_size, now);
            accepted = 0;
        }
        screen_ooo_drain(c, now);
    }
    if (in.flags & SYNCPLAY_TCP6_FIN) {
        if (in.sequence + (uint32_t)in.payload_size == c->peer.next)
            c->peer.next += 1;
        c->state = 3;
        printf("%s=peer_closed t_ms=%ld\n", c->name, now);
        airplay_finish(now);
    }
    if (in.payload_size > 0 || (in.flags & SYNCPLAY_TCP6_FIN)) {
        airplay_send(c, SYNCPLAY_TCP6_ACK, c->our_next, NULL, 0, 0);
        c->acks_sent++;
    }
    /* Handle the data after acknowledging it, so the iPhone does not resend
     * while SRP runs. */
    if (accepted)
        airplay_receive(c, in.payload, in.payload_size, now);
}

/* Resend unacknowledged data. */
static void airplay_tick(struct airplay_conn *c, long now)
{
    if (c->state != 2 || c->tx_size == 0 || now - c->tx_sent_ms < AIRPLAY_RESEND_MS)
        return;
    if (c->tx_resends >= AIRPLAY_MAX_RESENDS) {
        if (c->tx_resends++ == AIRPLAY_MAX_RESENDS) {
            printf("%s=unacknowledged bytes=%lu t_ms=%ld\n", c->name,
                   (unsigned long)c->tx_size, now);
            airplay_finish(now);
        }
        return;
    }
    airplay_send_range(c, 0, c->tx_size);
    c->resent++;
    c->tx_resends++;
    c->tx_sent_ms = now;
}

/* Reset the connection when the probe ends, so the iPhone does not wait. */
static void airplay_close(struct airplay_conn *c)
{
    if (c->state == 1 || c->state == 2) {
        airplay_send(c, SYNCPLAY_TCP6_RST | SYNCPLAY_TCP6_ACK, c->our_next, NULL, 0, 0);
        c->state = 3;
    }
}

/* NTP64 now, from the realtime clock: only differences matter here. */
static uint64_t ntp_now(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_REALTIME, &ts);
    return (((uint64_t)ts.tv_sec + 2208988800u) << 32) |
           (((uint64_t)ts.tv_nsec << 32) / 1000000000u);
}

static void timing_send(const uint8_t packet[32], uint16_t port, const uint8_t mac[6],
                        const uint8_t ip[16])
{
    struct syncplay_udp6_datagram d;
    uint8_t frame[128];
    size_t size;

    memset(&d, 0, sizeof(d));
    memcpy(d.source_mac, ncm_host_mac, 6);
    memcpy(d.destination_mac, mac, 6);
    memcpy(d.source, ncm_host_address, 16);
    memcpy(d.destination, ip, 16);
    d.source_port = AIRPLAY_TIMING_PORT;
    d.destination_port = port;
    d.payload = packet;
    d.payload_size = SYNCPLAY_TIMING_PACKET;
    size = syncplay_udp6_build(&d, frame, sizeof(frame));
    if (size == 0 || !ncm_transmit(frame, size))
        airplay_timing.bad++;
}

/* A datagram to our timing port: answer the iPhone's requests, measure its
 * answers to ours. */
static void timing_on_datagram(const uint8_t *frame, size_t size)
{
    struct syncplay_udp6_datagram in;
    uint8_t out[SYNCPLAY_TIMING_PACKET];
    uint64_t received = ntp_now(), originate, peer_receive, peer_transmit;
    int64_t rtt, offset;

    if (syncplay_udp6_parse(frame, size, &in) != 0 || in.destination_port != AIRPLAY_TIMING_PORT) {
        airplay_timing.bad++;
        return;
    }
    if (syncplay_timing_answer(in.payload, in.payload_size, received, ntp_now(), out) == 0) {
        airplay_timing.peer_requests++;
        timing_send(out, in.source_port, in.source_mac, in.source);
        airplay_timing.answered++;
        if (airplay_timing.peer_requests == 1)
            printf("airplay_timing=peer_request_answered t_ms=%ld\n", elapsed_since_start());
        return;
    }
    if (syncplay_timing_read_response(in.payload, in.payload_size, &originate, &peer_receive,
                                      &peer_transmit) != 0 ||
        airplay_timing.pending == 0 || originate != airplay_timing.pending) {
        airplay_timing.bad++;
        return;
    }
    airplay_timing.pending = 0;
    syncplay_timing_measure(originate, peer_receive, peer_transmit, received, &rtt, &offset);
    if (airplay_timing.responses == 0 || rtt < airplay_timing.rtt_min_us)
        airplay_timing.rtt_min_us = rtt;
    if (airplay_timing.responses == 0 || rtt > airplay_timing.rtt_max_us)
        airplay_timing.rtt_max_us = rtt;
    airplay_timing.offset_us = offset;
    airplay_timing.responses++;
    always_alive_ms = elapsed_since_start();
    if (airplay_timing.responses == 1) {
        printf("airplay_timing=first_response rtt_us=%ld t_ms=%ld\n", (long)rtt,
               elapsed_since_start());
        checkpoint("airplay_timing");
    }
}

/* Once SETUP gave the iPhone's timing port: one request a second. */
static void timing_tick(long now)
{
    uint8_t packet[SYNCPLAY_TIMING_PACKET];

    if (airplay_timing.peer_port == 0 || airplay.state != 2 ||
        now < airplay_timing.next_request_ms ||
        (!always_on && airplay_timing.sent >= AIRPLAY_TIMING_MAX_REQUESTS))
        return;
    airplay_timing.pending = ntp_now();
    syncplay_timing_request(packet, airplay_timing.pending);
    timing_send(packet, airplay_timing.peer_port, airplay.peer.mac, airplay.peer.ip);
    airplay_timing.sent++;
    /* Revision 48: always-on keeps the exchange going (every 3 s after the
     * first 60). r46 stopped it after 60 requests, so 20 s later its own
     * silence rule ended the session in the middle of a drive. */
    airplay_timing.next_request_ms = now + (always_on && airplay_timing.sent > AIRPLAY_TIMING_MAX_REQUESTS
                                            ? 3000 : AIRPLAY_TIMING_INTERVAL_MS);
}

static void ncm_on_frame(void *context, const uint8_t *frame, size_t size)
{
    struct syncplay_frame_class kind;
    uint8_t reply[128];
    size_t reply_size;

    (void)context;
    ncm.frames++;
    if (ncm.first_frame_ms == 0)
        ncm.first_frame_ms = elapsed_since_start();
    syncplay_frame_classify(frame, size, ncm_host_address, &kind);
    if (!kind.ipv6) {
        ncm.other_ethertype++;
        return;
    }
    ncm.ipv6++;
    if (kind.to_address) {
        ncm.to_us++;
        always_alive_ms = elapsed_since_start(); /* revision 48: any frame for us */
    }
    if (kind.icmpv6_type >= 0)
        ncm.icmpv6[kind.icmpv6_type & 0xff]++;
    if (kind.solicits_address) {
        ncm.solicitations_for_us++;
        reply_size = syncplay_ndp_advertise(frame, size, ncm_host_address, ncm_host_mac, reply,
                                            sizeof(reply));
        if (reply_size > 0)
            ncm_send_frame(reply, reply_size);
    }
    if (kind.next_header == 6 && kind.to_address && kind.destination_port == AIRPLAY_PORT)
        airplay_on_segment(&airplay, frame, size);
    if (kind.next_header == 6 && kind.to_address && kind.destination_port == AIRPLAY_EVENT_PORT)
        airplay_on_segment(&airplay_event, frame, size);
    if (kind.next_header == 6 && kind.to_address && kind.destination_port == AIRPLAY_SCREEN_PORT)
        airplay_on_segment(&airplay_screen, frame, size);
    if (kind.next_header == 17 && kind.to_address && kind.destination_port == AIRPLAY_TIMING_PORT)
        timing_on_datagram(frame, size);
    if (kind.next_header == 17 && kind.to_address && kind.destination_port >= AIRPLAY_AUDIO_PORT &&
        kind.destination_port < AIRPLAY_AUDIO_PORT + 2 * AUDIO_SLOTS)
        audio_on_datagram(frame, size);
    if (kind.next_header == 17 && kind.to_address &&
        kind.destination_port == AIRPLAY_KEEPALIVE_PORT)
        airplay_timing.keep_alive++;
    if (kind.next_header == 6 && kind.tcp_syn) {
        count_port(ncm.syn, kind.destination_port);
        if (ncm.first_syn_ms == 0 && kind.destination_port == AIRPLAY_PORT && kind.to_address) {
            ncm.first_syn_ms = elapsed_since_start();
            printf("ncm_airplay_syn=seen t_ms=%ld\n", ncm.first_syn_ms);
            checkpoint("ncm_airplay_syn");
        }
    } else if (kind.next_header == 6) {
        ncm.tcp_other++;
    } else if (kind.next_header == 17) {
        count_port(ncm.udp, kind.destination_port);
    }
}

/* One NCM read: parse the block and answer what needs answering. Returns
 * the block size, 0 when empty, -1 on failure. */
static int ncm_read_once(void)
{
    const char *reason = "";
    long started_ms, spent;
    int count;

    /* r20 recorded nothing after 0x4300: time every read to see whether
     * an idle NCM read blocks on QNX. */
    started_ms = elapsed_since_start();
    /* A stale buffer must not pass for a block start. */
    memset(ncm.in_buffer, 0, 4);
    partial_pipe = ncm.partial_disabled ? NULL : ncm.in_pipe;
    stats_pipe = ncm.in_pipe;
    partial_last = 0;
    count = bulk_transfer(ncm.in_pipe, ncm.in_urb, 1, ncm.in_buffer, NCM_IN_CAPACITY, NCM_READ_MS,
                          &reason);
    partial_pipe = NULL;
    stats_pipe = NULL;
    spent = elapsed_since_start() - started_ms;
    ncm.polls++;
    ncm.poll_total_ms += spent;
    if (spent >= 1000 && ncm.poll_max_ms < 1000)
        printf("ncm_read=slow spent_ms=%ld before_start=%d\n", spent, ncm.start_sessions == 0);
    if (spent > ncm.poll_max_ms)
        ncm.poll_max_ms = spent;
    if (count < 0) {
        if (ncm.poll_failed++ == 0)
            printf("ncm_read=failed reason=%s spent_ms=%ld\n", reason, spent);
        return -1;
    }
    if (count == 0) {
        ncm.poll_empty++;
        ncm.empty_run++;
        return 0;
    }
    if (partial_last) {
        /* A partial read starts a block, or continues one the stream is
         * holding; anything else is refused. */
        int pending = ncm.stream.size >= 4 && memcmp(ncm.stream.data, "NCMH", 4) == 0;

        if (!pending && (count < 4 || memcmp(ncm.in_buffer, "NCMH", 4) != 0)) {
            ncm.partial_rejected++;
            ncm.poll_empty++;
            ncm.empty_run++;
            return 0;
        }
        ncm.partial_kept++;
        ncm.partial_window = 2;
    }
    ncm.poll_data++;
    ncm.transfers++;
    if (count >= NCM_IN_CAPACITY)
        ncm.full_reads++;
    {
        unsigned long damage = ncm.stream.resyncs + ncm.stream.bad_blocks + ncm.stream.overflows;
        unsigned long resyncs = ncm.stream.resyncs, skipped = ncm.stream.skipped_bytes;
        size_t held = ncm.stream.size;
        int block_start = count >= 4 && memcmp(ncm.in_buffer, "NCMH", 4) == 0;

        (void)syncplay_ntb16_stream_push(&ncm.stream, ncm.in_buffer, (size_t)count, ncm_on_frame, NULL);
        if (ncm.stream.resyncs != resyncs && ncm.resync_events++ < 8)
            printf("ncm_resync_event=read:%d block_start:%d partial:%d held:%lu after_empty:%u "
                   "skipped:%lu t_ms=%ld\n",
                   count, block_start, partial_last, (unsigned long)held, ncm.empty_run,
                   ncm.stream.skipped_bytes - skipped, elapsed_since_start());
        ncm.empty_run = 0;
        if (ncm.partial_window > 0) {
            ncm.partial_window--;
            if (ncm.stream.resyncs + ncm.stream.bad_blocks + ncm.stream.overflows != damage &&
                ++ncm.partial_suspect >= 3 && !ncm.partial_disabled) {
                ncm.partial_disabled = 1;
                printf("usb_in_partial=disabled reason:stream_damage kept:%lu\n", ncm.partial_kept);
            }
        }
    }
    ncm.bad_blocks = (unsigned)ncm.stream.bad_blocks;
    return count;
}

static void ncm_poll(void)
{
    int reads = 0;

    if (!ncm.active)
        return;
    ncm_poll_status();
    /* A read that blocked for a second or more would starve identification
     * and MFi: in that case leave the network alone until 0x4301. */
    if (ncm.poll_max_ms >= 1000 && ncm.start_sessions == 0)
        return;
    /* Revision 25: once the link is open, read until the iPhone has nothing
     * more (at most 16 blocks); r24 read one block per loop pass and the
     * iPhone's TCP waited on it. Revision 39: at most 64, the reads now
     * returning as soon as a block is in. */
    while (ncm_read_once() > 0 && ncm.link_opened_ms != 0 && ++reads < 64)
        ;
    if ((unsigned)reads > ncm.max_drained)
        ncm.max_drained = (unsigned)reads;
}

static int send_start_session(long now)
{
    static const char hex[] = "0123456789abcdef";
    uint8_t message[256];
    char public_key[65], identifier[18];
    size_t size, i;

    /* Revision 25: the accessory's AirPlay Ed25519 public key, lowercase
     * hex, as DiPlay sends identity.publicKeyHex. */
    airplay_identity_prepare();
    if (!airplay_identity_ready)
        return -1;
    for (i = 0; i < 32; i++) {
        public_key[2 * i] = hex[airplay_identity.public_key[i] >> 4];
        public_key[2 * i + 1] = hex[airplay_identity.public_key[i] & 0x0f];
    }
    public_key[64] = '\0';
    snprintf(identifier, sizeof(identifier), "%02x:%02x:%02x:%02x:%02x:%02x", ncm_host_mac[0],
             ncm_host_mac[1], ncm_host_mac[2], ncm_host_mac[3], ncm_host_mac[4], ncm_host_mac[5]);
    size = syncplay_iap2_carplay_start_session("fe80::2", AIRPLAY_PORT, identifier,
                                               public_key, "950.7.1", message, sizeof(message));
    if (size == 0 ||
        syncplay_iap2_link_send(&iap2, 10, message, size, (uint32_t)now) != SYNCPLAY_IAP2_LINK_OK) {
        printf("carplay_start_session=send_failed\n");
        return -1;
    }
    ncm.start_session_sent = 1;
    ncm.start_sessions++;
    ncm.start_session_ms = now;
    if (ncm.start_sessions == 1)
        ncm.messages_at_start = iap2_seen.control_messages;
    printf("carplay_start_session=sent attempt=%u bytes=%lu address=fe80::2 port=%d "
           "device_identifier=%s public_key=ed25519 source_version=950.7.1 t_ms=%ld\n",
           ncm.start_sessions, (unsigned long)size, AIRPLAY_PORT,
           ncm_mac_from_iphone ? "iphone_mac" : "fallback", now);
    checkpoint("carplay_start_session");
    return 0;
}

/* After a dead check: release NCM and test again, then reopen the USBMUX
 * pipes (keeping the USBMUX sequence numbers) and test again. */
static void ncm_try_recovery(void)
{
    uint16_t tx_sequence, acknowledgement;

    ncm_release();
    if (usbmux_check("after_ncm_release")) {
        ncm.recovered_by = "ncm_release";
        return;
    }
    tx_sequence = mux.tx_sequence;
    acknowledgement = mux.acknowledgement;
    mux_release();
    if (mux_device == NULL || usbmux_open_pipes(mux_device, "reopen_after_ncm") != 0) {
        ncm.recovered_by = "none";
        return;
    }
    mux.tx_sequence = tx_sequence;
    mux.acknowledgement = acknowledgement;
    ncm.recovered_by = usbmux_check("after_usbmux_reopen") ? "usbmux_reopen" : "none";
}

/* Revision 22: activate NCM one step at a time after CarPlayAvailability,
 * testing USBMUX before and after each step, then after one NCM read and
 * one NCM write. Returns 0 when NCM is up and USBMUX still works. */
static int ncm_bring_up_checked(void)
{
    static const enum syncplay_ncm_announcement first = SYNCPLAY_NCM_DAD_SOLICITATION;
    uint8_t frame[128];
    size_t size;

    if (!usbmux_check("baseline")) {
        ncm.baseline_dead = 1;
        return -1;
    }
    if (ncm_activate(usbmux_check) != 0) {
        if (ncm.broken_step != NULL)
            ncm_try_recovery();
        else
            ncm_release();
        return -1;
    }
    ncm_poll();
    if (!usbmux_check("ncm_read")) {
        ncm.broken_step = "ncm_read";
        ncm_try_recovery();
        return -1;
    }
    /* Before CarPlayStartSession the iPhone is expected to refuse it. */
    size = syncplay_ncm_announcement(first, ncm_host_address, ncm_host_mac, frame, sizeof(frame));
    printf("ncm_first_write=%s\n", size > 0 && ncm_transmit(frame, size) ? "accepted" : "refused");
    if (!usbmux_check("ncm_write")) {
        ncm.broken_step = "ncm_write";
        ncm_try_recovery();
        return -1;
    }
    return 0;
}

static void print_ports(const char *key, const struct port_count *ports)
{
    size_t i;

    printf("%s=", key);
    for (i = 0; i < NCM_MAX_PORTS && ports[i].count != 0; i++)
        printf("%s%d:%u", i == 0 ? "" : ",", ports[i].port, ports[i].count);
    printf("%s\n", ports[0].count == 0 ? "none" : "");
}

static void print_ncm_summary(void)
{
    unsigned i;
    int first = 1;

    printf("ncm_summary=transfers:%u bad_blocks:%u frames:%u ipv6:%u other_ethertype:%u "
           "to_head_unit:%u first_frame_ms:%ld\n",
           ncm.transfers, ncm.bad_blocks, ncm.frames, ncm.ipv6, ncm.other_ethertype, ncm.to_us,
           ncm.first_frame_ms);
    printf("ncm_stream=blocks:%lu bad:%lu resyncs:%lu pads:%lu skipped_bytes:%lu overflows:%lu\n",
           ncm.stream.blocks, ncm.stream.bad_blocks, ncm.stream.resyncs, ncm.stream.pads,
           ncm.stream.skipped_bytes, ncm.stream.overflows);
    printf("usb_in_partial=reads:%lu bytes:%lu kept:%lu rejected:%lu full:%lu ignored:%lu suspect:%u disabled:%d\n",
           in_partial_reads, in_partial_bytes, ncm.partial_kept, ncm.partial_rejected, in_partial_full,
           in_partial_ignored, ncm.partial_suspect, ncm.partial_disabled);
    printf("usb_in_reads=complete:%lu timeout_empty:%lu no_status:%lu no_status_with_bytes:%lu "
           "no_status_bytes:%lu header_unreported:%lu full:%lu\n",
           in_complete, in_timeout_empty, in_nostatus, in_nostatus_with_bytes, in_nostatus_bytes,
           in_header_unreported, ncm.full_reads);
    printf("usb_in_recovered=headers:%lu\n", in_header_recovered);
    printf("ncm_icmpv6=");
    for (i = 0; i < 256; i++) {
        if (ncm.icmpv6[i] != 0) {
            printf("%s%u:%u", first ? "" : ",", i, ncm.icmpv6[i]);
            first = 0;
        }
    }
    printf("%s\n", first ? "none" : "");
    printf("ncm_neighbor=solicitations_for_head_unit:%u advertisements_sent:%u failures:%u\n",
           ncm.solicitations_for_us, ncm.advertisements_sent, ncm.advertisement_failures);
    printf("ncm_loop=passes:%u max_pass_ms:%ld max_drained:%u\n", ncm.loop_passes,
           ncm.loop_max_ms, ncm.max_drained);
    printf("ncm_reads=polls:%u data:%u empty:%u failed:%u max_ms:%ld total_ms:%ld\n", ncm.polls,
           ncm.poll_data, ncm.poll_empty, ncm.poll_failed, ncm.poll_max_ms, ncm.poll_total_ms);
    printf("ncm_status=reads:%u notifications:%u\n", ncm.status_reads, ncm.notifications);
    printf("ncm_out=attempts:%u accepted:%u refused:%u announcement_rounds:%u link_opened_ms:%ld\n",
           ncm.out_attempts, ncm.out_accepted, ncm.out_refused, ncm.announcement_rounds,
           ncm.link_opened_ms);
    printf("ncm_start_sessions=%u iap2_messages_after_start=%u\n", ncm.start_sessions,
           iap2_seen.control_messages - ncm.messages_at_start);
    print_ports("ncm_tcp_syn_ports", ncm.syn);
    printf("ncm_tcp_other=%u\n", ncm.tcp_other);
    print_ports("ncm_udp_ports", ncm.udp);
    printf("airplay_tcp_summary=syns:%u syn_acks:%u established_ms:%ld data_segments:%u "
           "acks_sent:%u out_of_order:%u resets:%u refused:%u send_failures:%u resent:%u "
           "bytes_in:%lu bytes_out:%lu\n",
           airplay.syns, airplay.syn_acks, airplay.established_ms, airplay.data_segments,
           airplay.acks_sent, airplay.out_of_order, airplay.resets, airplay.refused,
           airplay.send_failures, airplay.resent, airplay.bytes_in, airplay.bytes_out);
    printf("airplay_rtsp_summary=requests:%u responses:%u unanswered:%u encrypted_requests:%u "
           "bad_messages:%u decrypt_failures:%u\n",
           airplay.requests, airplay.responses, airplay.unanswered, airplay.encrypted_requests,
           airplay.bad_messages, airplay.decrypt_failures);
    printf("airplay_session_summary=auth_setups:%u auth_setup_failures:%u info:%u setups:%u "
           "session_setups:%u stream_setups:%u other_answered:%u\n",
           airplay.auth_setups, airplay.auth_setup_failures, airplay.infos, airplay.setups,
           airplay.session_setups, airplay.stream_setups, airplay.other_answered);
    printf("airplay_event_summary=connected:%s requests:%u responses:%u decrypt_failures:%u "
           "bytes_in:%lu bytes_out:%lu resets:%u\n",
           airplay_event.established_ms != 0 ? "yes" : "no", airplay_event.requests,
           airplay_event.responses, airplay_event.decrypt_failures, airplay_event.bytes_in,
           airplay_event.bytes_out, airplay_event.resets);
    printf("airplay_timing_summary=peer_port:%s requests_sent:%u responses:%u peer_requests:%u "
           "answered:%u rtt_min_us:%ld rtt_max_us:%ld offset_ms:%ld bad:%u keep_alive:%u\n",
           airplay_timing.peer_port != 0 ? "yes" : "no", airplay_timing.sent,
           airplay_timing.responses, airplay_timing.peer_requests, airplay_timing.answered,
           (long)airplay_timing.rtt_min_us, (long)airplay_timing.rtt_max_us,
           (long)(airplay_timing.offset_us / 1000), airplay_timing.bad, airplay_timing.keep_alive);
    audio_source_detach();
    audio_summary();
    printf("airplay_screen_summary=set_up:%d connected:%d configs:%lu frames:%lu idr:%lu bytes:%lu "
           "max_frame:%lu bad_frames:%lu others:%lu failed:%d first_to_last_ms:%ld "
           "sender_span_ms:%lu record:%s\n",
           airplay_video.set_up, airplay_video.connected, airplay_video.reader.configs,
           airplay_video.frames, airplay_video.idr, airplay_video.bytes, airplay_video.max_frame,
           airplay_video.bad_frames, airplay_video.reader.others, airplay_video.reader.failed,
           airplay_video.frames > 0 ? airplay_video.last_ms - airplay_video.first_ms : 0L,
           (unsigned long)((airplay_video.last_ns - airplay_video.first_ns) / 1000000u),
           airplay_video.record_result != NULL ? airplay_video.record_result : "none");
    printf("airplay_screen_tcp_summary=segments:%u out_of_order:%u kept:%lu filled:%lu "
           "filled_bytes:%lu dropped:%lu duplicates:%lu max_kept:%lu left:%u acks_sent:%u "
           "bytes_in:%lu event_out_of_order:%u\n",
           airplay_screen.data_segments, airplay_screen.out_of_order, screen_ooo.queued,
           screen_ooo.filled, screen_ooo.delivered_bytes, screen_ooo.dropped,
           screen_ooo.duplicates, screen_ooo.max_count, screen_ooo.count, airplay_screen.acks_sent,
           airplay_screen.bytes_in, airplay_event.out_of_order);
    live_summary();
    printf("airplay_pairing_summary=setup_state:%d verified:%d controllers:%u last:%s\n",
           airplay_pairing.setup_state, airplay_pairing.verified,
           airplay_identity.controller_count, syncplay_pairing_event_name(airplay_last_event));
}

/* Load the owner's identity before USB starts. Returns 0 when usable. */
static int prepare_identity(void)
{
    static struct syncplay_identity_files files;
    const char *directory = plain_absolute_path("SYNCPLAY_IDENTITY_DIR");
    const char *problem = "none";
    long started_ms;

    printf("identity_directory=%s\n", directory != NULL ? "set" : "missing");
    if (directory == NULL) {
        printf("usb_probe_result=identity_unusable\n");
        return -1;
    }
    if (syncplay_identity_load(directory, &files, &problem) != 0) {
        printf("identity=unusable problem=%s\nusb_probe_result=identity_unusable\n", problem);
        return -1;
    }
    memset(&mfi_provider, 0, sizeof(mfi_provider));
    if (syncplay_local_identity_provider_init(&mfi_provider, files.key, files.key_size,
                                              files.certificate, files.certificate_size) != 0) {
        syncplay_identity_clear(&files);
        syncplay_local_identity_provider_destroy(&mfi_provider);
        printf("identity=unusable problem=key_unusable\nusb_probe_result=identity_unusable\n");
        return -1;
    }
    mfi_provider_ready = 1;
    printf("identity=loaded certificate_bytes=%lu\n", (unsigned long)files.certificate_size);
    started_ms = elapsed_since_start();
    if (syncplay_identity_self_check(&mfi_provider, files.certificate, files.certificate_size,
                                     &problem) == 0) {
        printf("identity_self_check=passed sign_ms=%ld\n", elapsed_since_start() - started_ms);
    } else if (strcmp(problem, "certificate_unparsable") == 0 ||
               strcmp(problem, "certificate_not_ec") == 0) {
        /* The iPhone is the judge of the certificate; only a key that
         * cannot sign, or signs for another certificate, stops the test. */
        printf("identity_self_check=skipped problem=%s\n", problem);
    } else {
        printf("identity_self_check=failed problem=%s\nusb_probe_result=identity_unusable\n",
               problem);
        syncplay_identity_clear(&files);
        return -1;
    }
    syncplay_identity_clear(&files);
    checkpoint("identity_ready");
    return 0;
}

static int send_mfi_certificate(long now)
{
    static uint8_t certificate[SYNCPLAY_IDENTITY_MAX_FILE];
    static uint8_t message[SYNCPLAY_IAP2_LINK_MAX_PAYLOAD];
    size_t certificate_size = 0, size = 0;

    if (syncplay_auth_request(&mfi_provider, SYNCPLAY_AUTH_READ_CERTIFICATE, NULL, 0, certificate,
                              sizeof(certificate), &certificate_size) == SYNCPLAY_AUTH_OK)
        size = syncplay_iap2_single_parameter(0xaa01, 0, certificate, certificate_size, message,
                                              sizeof(message));
    OPENSSL_cleanse(certificate, sizeof(certificate));
    if (size == 0) {
        printf("mfi_certificate=too_large_or_unavailable\n");
        return -1;
    }
    if (syncplay_iap2_link_send(&iap2, 10, message, size, (uint32_t)now) != SYNCPLAY_IAP2_LINK_OK) {
        printf("mfi_certificate=send_failed\n");
        return -1;
    }
    mfi.certificate_sent++;
    printf("mfi_certificate=sent bytes=%lu t_ms=%ld\n", (unsigned long)size, now);
    checkpoint("mfi_certificate_sent");
    return 0;
}

static int send_mfi_response(const struct syncplay_iap2_message *request, long now)
{
    struct syncplay_iap2_parameter challenge;
    uint8_t signature[64], message[96];
    size_t written = 0, size;
    long started_ms;

    if (syncplay_iap2_parameter_find(request, 0, &challenge) != 1) {
        printf("mfi_challenge=missing\n");
        return -1;
    }
    printf("mfi_challenge=received bytes=%lu t_ms=%ld\n", (unsigned long)challenge.size, now);
    started_ms = elapsed_since_start();
    if (syncplay_auth_request(&mfi_provider, SYNCPLAY_AUTH_SIGN_CHALLENGE, challenge.data,
                              challenge.size, signature, sizeof(signature), &written) !=
            SYNCPLAY_AUTH_OK || written != sizeof(signature)) {
        printf("mfi_response=sign_failed\n");
        return -1;
    }
    size = syncplay_iap2_single_parameter(0xaa03, 0, signature, sizeof(signature), message,
                                          sizeof(message));
    OPENSSL_cleanse(signature, sizeof(signature));
    if (size == 0 ||
        syncplay_iap2_link_send(&iap2, 10, message, size, (uint32_t)now) != SYNCPLAY_IAP2_LINK_OK) {
        printf("mfi_response=send_failed\n");
        return -1;
    }
    mfi.responses_sent++;
    printf("mfi_response=sent bytes=64 sign_ms=%ld t_ms=%ld\n",
           elapsed_since_start() - started_ms, elapsed_since_start());
    checkpoint("mfi_response_sent");
    return 0;
}

/* Handle queued 0x1D0x and 0xAA0x messages. Returns -1 when sending
 * failed. */
static int handle_identification(long now, long *listen_until)
{
    unsigned i;
    int result = 0;

    for (i = 0; i < iap2_seen.pending_count; i++) {
        struct syncplay_iap2_message message;
        struct syncplay_iap2_rejection rejection;

        if (syncplay_iap2_message_parse(iap2_seen.pending[i].bytes, iap2_seen.pending[i].size,
                                        &message) != 0) {
            printf("identification_message=malformed\n");
            continue;
        }
        switch (message.id) {
        case SYNCPLAY_IAP2_START_IDENTIFICATION:
            if (ident.sent < 2 && !ident.accepted && send_identification(now) != 0)
                result = -1;
            break;
        case SYNCPLAY_IAP2_IDENTIFICATION_ACCEPTED:
            ident.accepted = 1;
            printf("identification=accepted attempt=%u t_ms=%ld\n", ident.sent, now);
            checkpoint("identification_accepted");
            monitor_state("attached");
            *listen_until = now + IAP2_LISTEN_MS;
            break;
        case SYNCPLAY_IAP2_IDENTIFICATION_REJECTED:
            (void)syncplay_iap2_rejection_parse(&message, &rejection);
            printf("identification=rejected attempt=%u malformed=%d t_ms=%ld\n", ident.sent,
                   rejection.malformed, now);
            print_id_list("identification_rejected_parameters", rejection.parameter_ids,
                          rejection.parameter_count);
            print_id_list("identification_unsupported_messages", rejection.message_ids,
                          rejection.message_count);
            checkpoint("identification_rejected");
            if (ident.sent == 1 && syncplay_iap2_rejection_omittable(&rejection)) {
                memcpy(ident.omitted, rejection.message_ids,
                       rejection.message_count * sizeof(rejection.message_ids[0]));
                ident.omitted_count = rejection.message_count;
                if (send_identification(now) != 0)
                    result = -1;
            } else {
                ident.rejected = 1;
                ident.finished = 1;
            }
            break;
        case 0xaa00: /* RequestAuthenticationCertificate */
            if (authenticate && send_mfi_certificate(now) != 0) {
                result = -1;
                ident.finished = 1;
            }
            break;
        case 0xaa02: /* RequestAuthenticationChallengeResponse */
            if (authenticate && send_mfi_response(&message, now) != 0) {
                result = -1;
                ident.finished = 1;
            }
            break;
        case 0xaa04: /* AuthenticationFailed */
            if (authenticate) {
                mfi.failed = 1;
                printf("mfi_authentication=failed t_ms=%ld\n", now);
                checkpoint("mfi_failed");
                ident.finished = 1;
            }
            break;
        case 0xaa05: /* AuthenticationSucceeded */
            if (authenticate) {
                mfi.succeeded = 1;
                printf("mfi_authentication=succeeded t_ms=%ld\n", now);
                checkpoint("mfi_succeeded");
                monitor_state("attached");
                *listen_until = now + (control_mode ? CONTROL_LISTEN_MS : MFI_AFTER_SUCCESS_MS);
                if (control_mode && send_control_bring_up(now) != 0) {
                    result = -1;
                    ident.finished = 1;
                }
            }
            break;
        case 0x4300: /* CarPlayAvailability */
            if (authenticate)
                report_availability(&message, now);
            /* Bring the USB network up, then start the session (DiPlay
             * answers 0x4300 with 0x4301). Revision 22 activates NCM step
             * by step and tests USBMUX after each step; the checks take
             * time, so the clock is read again afterwards. */
            if (ncm_mode && !ncm.start_session_sent && !ncm.active && ncm.checks == 0) {
                if (ncm_bring_up_checked() != 0) {
                    ident.finished = 1;
                    result = -1;
                    break;
                }
                now = elapsed_since_start();
                if (send_start_session(now) != 0) {
                    ident.finished = 1;
                    result = -1;
                    break;
                }
                *listen_until = now + NCM_LISTEN_MS;
            }
            break;
        default:
            break;
        }
    }
    iap2_seen.pending_count = 0;
    return result;
}

/* Returns 0 when the link connected (and, in the identification mode, the
 * iPhone accepted identification). Prints the result line. */
static int carkit_iap2_link(struct tcp_conn *conn, struct syncplay_tls *tls)
{
    static const struct syncplay_iap2_link_params wired = {
        1, 4, SYNCPLAY_IAP2_LINK_FRAME_CAPACITY, 0, 0, 0, 0, 3,
        { { 10, SYNCPLAY_IAP2_SESSION_CONTROL, 2 },
          { 11, SYNCPLAY_IAP2_SESSION_EXTERNAL_ACCESSORY, 1 },
          { 12, SYNCPLAY_IAP2_SESSION_FILE_TRANSFER, 2 } }
    };
    static uint8_t plain[16384];
    long started_ms = elapsed_since_start(), listen_until = 0;
    int connected = 0, closed = 0;
    unsigned i;

    memset(&iap2_seen, 0, sizeof(iap2_seen));
    iap2_seen.accepted_index = -1;
    memset(&ident, 0, sizeof(ident));
    ident.next_message = -1;
    memset(&mfi, 0, sizeof(mfi));
    memset(&carplay_control, 0, sizeof(carplay_control));
    memset(&ncm, 0, sizeof(ncm));
    /* Revision 21 opened NCM here, before iAP2, and the iAP2 link never
     * connected on the APIM. Revision 22 opens it after 0x4300 again. */
    checkpoint("iap2_start");
    if (syncplay_iap2_link_init(&iap2, &wired, 99, on_iap2_packet, &iap2_seen) != 0 ||
        syncplay_iap2_link_start_wired(&iap2, (uint32_t)started_ms) != 0 ||
        iap2_flush(conn, tls) != 0) {
        printf("iap2_link=setup_failed\nusb_probe_result=iap2_link_failed\n");
        return -1;
    }
    for (;;) {
        long now = elapsed_since_start(), read;
        int waited;

        if (!connected && iap2.state == SYNCPLAY_IAP2_LINK_CONNECTED) {
            connected = 1;
            listen_until = now + IAP2_LISTEN_MS;
            printf("iap2_link=connected t_ms=%ld\n", now);
            print_iap2_peer();
            checkpoint("iap2_connected");
        }
        if (identify && iap2_seen.pending_count > 0 &&
            handle_identification(now, &listen_until) != 0)
            closed = closed || iap2.state == SYNCPLAY_IAP2_LINK_FAILED;
        /* After acceptance, the first following message is what we came
         * for; the probe cannot answer it without the MFi identity. */
        if (identify && !authenticate && ident.accepted && iap2_seen.accepted_index >= 0 &&
            iap2_seen.control_messages > (unsigned)iap2_seen.accepted_index + 1) {
            ident.next_message = iap2_seen.ids[iap2_seen.accepted_index + 1];
            ident.finished = 1;
        }
        /* Revision 62: name the reason the session loop ends (the r60 car
         * session ended after 152 s with no reason in the report). */
        {
            const char *why = NULL;

            if (iap2.state == SYNCPLAY_IAP2_LINK_FAILED)
                why = "iap2_link_failed";
            else if (closed)
                why = "closed";
            else if (ident.finished)
                why = "identification_finished";
            else if (connected && now >= listen_until)
                why = "listen_window_over";
            else if (connected && !ncm_mode && iap2_seen.control_messages >= IAP2_MAX_RECORDED)
                why = "message_limit";
            else if (!connected && now - started_ms >= IAP2_CONNECT_MS)
                why = "iap2_connect_timeout";
            if (why) {
                printf("session_loop_end=%s t_ms=%ld\n", why, now);
                break;
            }
        }
        /* Revision 25: time each pass once the link is open (r24 read NCM
         * about every 600 ms). */
        if (ncm.link_opened_ms != 0) {
            if (ncm.loop_last_ms != 0 && now - ncm.loop_last_ms > ncm.loop_max_ms)
                ncm.loop_max_ms = now - ncm.loop_last_ms;
            ncm.loop_last_ms = now;
            ncm.loop_passes++;
        }
        ncm_poll();
        if (ncm_mode) {
            /* Revision 22: one more check once NCM has been read for 2 s
             * after CarPlayStartSession. */
            if (ncm.start_sessions > 0 && !ncm.late_check_done &&
                now - ncm.start_session_ms >= 2000) {
                ncm.late_check_done = 1;
                if (!usbmux_check("after_start_session") && ncm.broken_step == NULL)
                    ncm.broken_step = "after_start_session";
                now = elapsed_since_start();
            }
            ncm_announce(now);
            airplay_tick(&airplay, now);
            airplay_tick(&airplay_event, now);
            airplay_tick(&airplay_screen, now);
            timing_tick(now);
            live_tick(now);
            /* Revision 25: keep listening while pairing progresses; stop 3 s
             * after the run has what it came for (or pairing failed). */
            if (airplay.extend_until > listen_until)
                listen_until = airplay.extend_until;
            if (airplay.finished_ms != 0 &&
                listen_until > airplay.finished_ms + AIRPLAY_AFTER_REQUEST_MS)
                listen_until = airplay.finished_ms + AIRPLAY_AFTER_REQUEST_MS;
            /* DiPlay's WiredStartAgain: start once more when the link
             * opened after the first start and no connection followed. */
            if (ncm.start_sessions == 1 && ncm.link_opened_ms >= ncm.start_session_ms &&
                ncm.first_syn_ms == 0 && now - ncm.link_opened_ms >= 3000 &&
                send_start_session(now) == 0)
                listen_until = now + NCM_LISTEN_MS;
            /* Revision 44: a late "connected" from the iPhone gets a full
             * listening window of its own. */
            if (ncm.late_connect_ms != 0 && ncm.late_connect_extended == 0 && airplay.finished_ms == 0 &&
                listen_until < ncm.late_connect_ms + NCM_LISTEN_MS) {
                listen_until = ncm.late_connect_ms + NCM_LISTEN_MS;
                ncm.late_connect_extended = 1;
            }
        }
        /* Revision 23: hand every decrypted record over in one pass (r22
         * handled one record per pass, about 1.1 s apart). */
        while ((read = syncplay_tls_read(tls, plain, sizeof(plain))) > 0)
            (void)syncplay_iap2_link_receive(&iap2, plain, (size_t)read, (uint32_t)now);
        if (read < 0) {
            closed = 1;
        } else {
            (void)syncplay_iap2_link_tick(&iap2, (uint32_t)now);
            /* Short USBMUX waits while the iPhone talks on NCM. Revision 50:
             * none when a message waits for our answer (it is answered at
             * the top of the next pass), 20 ms otherwise before the link. */
            waited = tcp_wait_more(conn, 0, now + (iap2_seen.pending_count > 0 ? 0 :
                                                   ncm.link_opened_ms != 0 ? 10 : 20));
            if (waited < 0)
                closed = 1;
            else if (waited > 0 && tls_feed_from(conn, tls) != 0)
                closed = 1;
        }
        if (iap2_flush(conn, tls) != 0)
            closed = 1;
    }
    /* Stop reading the network before the link goes down. */
    if (ncm.active && !ncm_mode)
        ncm_release();
    for (i = 0; i < iap2_seen.control_messages && i < IAP2_MAX_RECORDED; i++)
        printf("iap2_control_message=0x%04x length=%u t_ms=%ld\n", (unsigned)iap2_seen.ids[i],
               (unsigned)iap2_seen.lengths[i], iap2_seen.t_ms[i]);
    printf("iap2_control_messages=%u other_packets=%u dropped=%lu discarded_bytes=%lu\n",
           iap2_seen.control_messages, iap2_seen.other_packets, iap2.dropped_packets,
           iap2.discarded_bytes);
    if (iap2_seen.pending_dropped > 0)
        printf("iap2_identification_dropped=%u\n", iap2_seen.pending_dropped);
    if (connected && iap2.state == SYNCPLAY_IAP2_LINK_CONNECTED) {
        /* No MFi identity yet: end the link politely before closing. */
        syncplay_iap2_link_reset(&iap2);
        (void)iap2_flush(conn, tls);
        if (!identify) {
            printf("usb_probe_result=iap2_link_completed\n");
            return 0;
        }
        if (ncm_mode && mfi.succeeded) {
            int syn_seen = ncm.first_syn_ms != 0;

            printf("control_summary=bring_up:%d availability:%d messages:%u\n",
                   carplay_control.bring_up_sent, carplay_control.availability_seen,
                   iap2_seen.control_messages);
            airplay_close(&airplay);
            airplay_close(&airplay_event);
            airplay_close(&airplay_screen);
            live_end(elapsed_since_start(), "end");
            video_stop(elapsed_since_start(), airplay_video.frames > 0 ? "end" : "no_frames");
            print_ncm_summary();
            ncm_release();
            printf("usbmux_checks=%u dead:%u broken_step=%s recovered_by=%s\n", ncm.checks,
                   ncm.checks_dead, ncm.broken_step != NULL ? ncm.broken_step : "none",
                   ncm.recovered_by != NULL ? ncm.recovered_by : "not_needed");
            printf("usb_probe_result=%s\n",
                   !carplay_control.availability_seen ? "carplay_control_no_availability"
                   : ncm.baseline_dead ? "usbmux_check_failed_before_ncm"
                   : ncm.broken_step != NULL ? "ncm_breaks_usbmux"
                   : !ncm.start_session_sent ? "carplay_start_session_failed"
                   : live.reports_sent > 0 && live.command_ok > 0 ? "airplay_touch_answered"
                   : live.reports_sent > 0 ? "airplay_touch_sent"
                   : live.starts > 0 ? "airplay_live_started"
                   : live.file_frames > 0 ? "airplay_live_file_written"
                   : airplay_video.recorded ? "airplay_video_recorded"
                   : airplay_video.frames > 0 ? "airplay_screen_frames_received"
                   : airplay_video.connected ? "airplay_screen_connected"
                   : airplay_video.set_up ? "airplay_stream_setup_answered"
                   : airplay.stream_setups > 0 ? "airplay_stream_setup_received"
                   : airplay.session_setups > 0 ? "airplay_session_setup_answered"
                   : airplay.setups > 0 ? "airplay_setup_received"
                   : airplay.infos > 0 ? "airplay_info_sent"
                   : airplay.auth_setups > 0 ? "airplay_auth_setup_sent"
                   : airplay.auth_setup_failures > 0 ? "airplay_auth_setup_failed"
                   : airplay.encrypted_requests > 0 ? "airplay_control_request_received"
                   : airplay_pairing.verified ? "airplay_pair_verify_completed"
                   : airplay_pairing.setup_state == 6 ? "airplay_pair_setup_completed"
                   : airplay_last_event != SYNCPLAY_PAIRING_NONE ? "airplay_pairing_failed"
                   : airplay.requests > 0 ? "airplay_request_received"
                   : airplay.established_ms != 0 ? "airplay_tcp_no_request"
                   : airplay.syn_acks > 0 ? "airplay_tcp_not_established"
                   : syn_seen ? "ncm_airplay_connect_completed"
                   : ncm.frames > 0 ? "ncm_traffic_no_connect" : "ncm_silent");
            return airplay_pairing.verified ? 0 : -1;
        }
        if (control_mode && mfi.succeeded) {
            printf("mfi_summary=certificates:%d responses:%d succeeded:1 failed:0\n",
                   mfi.certificate_sent, mfi.responses_sent);
            printf("control_summary=bring_up:%d availability:%d messages:%u\n",
                   carplay_control.bring_up_sent, carplay_control.availability_seen,
                   iap2_seen.control_messages);
            printf("usb_probe_result=%s\n",
                   !carplay_control.bring_up_sent ? "carplay_control_send_failed"
                   : carplay_control.availability_seen ? "carplay_control_completed"
                                                      : "carplay_control_no_availability");
            return carplay_control.bring_up_sent && carplay_control.availability_seen ? 0 : -1;
        }
        if (authenticate && ident.accepted) {
            printf("mfi_summary=certificates:%d responses:%d succeeded:%d failed:%d\n",
                   mfi.certificate_sent, mfi.responses_sent, mfi.succeeded, mfi.failed);
            printf("usb_probe_result=%s\n",
                   mfi.succeeded ? "mfi_authentication_completed"
                   : mfi.failed ? "mfi_authentication_failed"
                   : mfi.certificate_sent == 0 ? "mfi_not_requested"
                   : mfi.responses_sent == 0 ? "mfi_no_challenge" : "mfi_no_answer");
            return mfi.succeeded ? 0 : -1;
        }
        if (ident.accepted) {
            printf("identification_next=%s\n",
                   ident.next_message >= 0 ? "recorded" : "none_before_timeout");
            if (ident.next_message >= 0)
                printf("identification_next_message=0x%04x\n", (unsigned)ident.next_message);
            printf("usb_probe_result=identification_completed\n");
            return 0;
        }
        printf("usb_probe_result=%s\n", ident.rejected ? "identification_rejected"
                                       : ident.sent > 0 ? "identification_no_answer"
                                                        : "identification_not_requested");
        return -1;
    }
    if (ncm_mode)
        ncm_release();
    printf("iap2_link=failed reason=%s stream=%s t_ms=%ld\n",
           iap2.state == SYNCPLAY_IAP2_LINK_FAILED ? iap2_failure_name(iap2.failure)
           : connected ? "closed_after_connect" : "not_connected",
           closed ? "closed" : "open", elapsed_since_start());
    printf("usb_probe_result=iap2_link_failed\n");
    return -1;
}

static void report_tls_failure(const char *label, const struct syncplay_tls *tls)
{
    int received = -1, sent = -1;
    unsigned long code = 0;

    syncplay_tls_failure(tls, &received, &sent, &code);
    printf("%s=failed received_alert=%d sent_alert=%d openssl_error=0x%08lx t_ms=%ld\n", label,
           received, sent, code, elapsed_since_start());
    checkpoint(NULL);
}

static void close_tls(struct tcp_conn *conn, struct syncplay_tls *tls)
{
    if (tls != NULL) {
        syncplay_tls_close_notify(tls);
        (void)tls_flush(conn, tls);
        syncplay_tls_free(tls);
    }
    tcp_close(conn);
}

/* Revision 15. After StartSession asked for TLS: run the handshake with the
 * record's root identity, ask ProductVersion through it, start
 * com.apple.carkit.service, connect to its port and run its TLS handshake
 * when EnableServiceSSL is set. Both connections are then closed; iAP2 over
 * carkit is the next milestone. Prints the result line. */
static int lockdown_tls_session(const char *root_certificate, const char *root_key)
{
    static char body[PAIR_BODY_CAPACITY];
    uint8_t message[1024];
    char value[128], error[64];
    struct syncplay_tls *session, *service = NULL;
    size_t length;
    long port = 0;
    int size, service_ssl, result = -1;

    checkpoint("tls_start");
    session = syncplay_tls_client_new(root_certificate, root_key);
    if (session == NULL) {
        printf("tls_session=setup_failed\nusb_probe_result=tls_setup_failed\n");
        lockdown_close();
        return -1;
    }
    if (tls_handshake_on(&lockdown_conn, session) != 0) {
        report_tls_failure("tls_session", session);
        printf("usb_probe_result=tls_session_failed\n");
        syncplay_tls_free(session);
        lockdown_close();
        return -1;
    }
    printf("tls_session=established version=%s cipher=%s t_ms=%ld\n",
           syncplay_tls_version(session), syncplay_tls_cipher(session), elapsed_since_start());
    checkpoint("tls_established");
    length = syncplay_lockdown_request("SyncPlay", "GetValue", "ProductVersion", message,
                                       sizeof(message));
    size = conn_exchange(&lockdown_conn, session, message, length, "GetValue", body, sizeof(body));
    if (size < 0 || syncplay_plist_string(body, (size_t)size, "Value", value, sizeof(value)) != 0) {
        printf("tls_query=failed\nusb_probe_result=tls_query_failed\n");
        close_tls(&lockdown_conn, session);
        return -1;
    }
    print_safe("tls_ios_version", value);

    length = syncplay_lockdown_start_service("SyncPlay", "com.apple.carkit.service", message,
                                             sizeof(message));
    size = conn_exchange(&lockdown_conn, session, message, length, "StartService", body,
                         sizeof(body));
    if (size < 0) {
        printf("carkit_service=no_reply\nusb_probe_result=carkit_service_failed\n");
        close_tls(&lockdown_conn, session);
        return -1;
    }
    if (syncplay_lockdown_error(body, (size_t)size, error, sizeof(error)) != 0) {
        printf("carkit_service=refused\n");
        print_safe("carkit_service_error", error);
        printf("usb_probe_result=carkit_service_refused\n");
        close_tls(&lockdown_conn, session);
        return -1;
    }
    if (syncplay_plist_integer(body, (size_t)size, "Port", &port) != 0 || port < 1 ||
        port > 0xffff) {
        printf("carkit_service=no_port\nusb_probe_result=carkit_service_failed\n");
        close_tls(&lockdown_conn, session);
        return -1;
    }
    service_ssl = syncplay_plist_bool(body, (size_t)size, "EnableServiceSSL");
    printf("carkit_service=started port=%ld ssl=%s t_ms=%ld\n", port,
           service_ssl == 1 ? "required" : "not_required", elapsed_since_start());
    checkpoint("carkit_started");

    if (tcp_connect(&service_conn, (uint16_t)port) != 0) {
        printf("usb_probe_result=carkit_connect_failed\n");
    } else {
        printf("carkit_connect=ok t_ms=%ld\n", elapsed_since_start());
        if (service_ssl != 1) {
            printf("carkit_tls=not_required\nusb_probe_result=carkit_service_completed\n");
            result = 0;
        } else if ((service = syncplay_tls_client_new(root_certificate, root_key)) == NULL) {
            printf("carkit_tls=setup_failed\nusb_probe_result=tls_setup_failed\n");
        } else if (tls_handshake_on(&service_conn, service) != 0) {
            report_tls_failure("carkit_tls", service);
            printf("usb_probe_result=carkit_tls_failed\n");
        } else {
            printf("carkit_tls=established version=%s cipher=%s t_ms=%ld\n",
                   syncplay_tls_version(service), syncplay_tls_cipher(service),
                   elapsed_since_start());
            checkpoint("carkit_tls");
            if (iap2_mode) {
                result = carkit_iap2_link(&service_conn, service);
            } else {
                printf("usb_probe_result=carkit_service_completed\n");
                result = 0;
            }
        }
        checkpoint("carkit_checked");
    }
    close_tls(&service_conn, service);
    close_tls(&lockdown_conn, session);
    return result;
}

/* Runs on the lockdown connection opened by usbmux_session. Prints the
 * result line. */
static int lockdown_pair_flow(void)
{
    static uint8_t message[PAIR_BODY_CAPACITY];
    static char body[PAIR_BODY_CAPACITY];
    static uint8_t escrow[PAIR_ESCROW_CAPACITY];
    struct syncplay_pair_record record;
    size_t message_size, escrow_size = 0;
    long window = SYNCPLAY_USB_PAIR_WINDOW_MS;
    long limit = (long)SYNCPLAY_USB_PAIR_WATCHDOG_SECONDS * 1000L - 15000L - elapsed_since_start();
    long deadline;
    unsigned attempt = 0, pending = 0, locked = 0;
    char error[64];
    int session, result = -1;

    memset(&record, 0, sizeof(record));
    if (existing_host_id[0] != '\0') {
        session = lockdown_start_session(existing_host_id, existing_system_buid, "existing");
        if (session == 1) {
            printf("pair_record=accepted_by_iphone\n");
            if (session_mode)
                return lockdown_tls_session(existing_root_certificate, existing_root_key);
            printf("usb_probe_result=lockdown_pair_completed\n");
            return 0;
        }
        if (session < 0) {
            printf("usb_probe_result=lockdown_session_failed\n");
            return -1;
        }
        printf("pair_record=rejected_by_iphone\n");
    }
    if (limit < window)
        window = limit > 0 ? limit : 0;
    deadline = elapsed_since_start() + window;
    checkpoint("pair_start");
    if ((pair_keys == NULL && generate_pair_keys() != 0) ||
        lockdown_set_untrusted_buid() != 0 || build_pair_record(&record) != 0) {
        printf("usb_probe_result=lockdown_pair_failed\n");
        syncplay_pair_record_clear(&record);
        return -1;
    }
    message_size = syncplay_lockdown_pair("SyncPlay", &record, message, sizeof(message));
    printf("pair_request_bytes=%lu\n", (unsigned long)message_size);
    for (;;) {
        int size = lockdown_exchange(message, message_size, "Pair", body, sizeof(body));
        int has_error;

        attempt++;
        if (size < 0) {
            printf("usb_probe_result=lockdown_pair_failed\n");
            break;
        }
        has_error = syncplay_lockdown_error(body, (size_t)size, error, sizeof(error));
        if (has_error == 0) {
            if (syncplay_plist_data(body, (size_t)size, "EscrowBag", escrow, sizeof(escrow),
                                    &escrow_size) != 0)
                escrow_size = 0;
            printf("lockdown_pair=accepted attempt=%u t_ms=%ld\n", attempt, elapsed_since_start());
            printf("escrow_bag=%s\n", escrow_size > 0 ? "received" : "absent");
            checkpoint("pair_accepted");
            monitor_state("attached");
            if (save_pair_record(&record, escrow, escrow_size) != 0) {
                printf("pair_record_saved=failed\nusb_probe_result=pair_record_save_failed\n");
                break;
            }
            printf("pair_record_saved=yes\n");
            checkpoint("pair_record_saved");
            session = lockdown_start_session(record.host_id, record.system_buid, "new");
            if (session == 1 && session_mode) {
                result = lockdown_tls_session(record.root_certificate, record.root_private_key);
            } else if (session == 1) {
                printf("usb_probe_result=lockdown_pair_completed\n");
                result = 0;
            } else {
                printf("usb_probe_result=lockdown_session_failed\n");
            }
            break;
        }
        if (has_error < 0) {
            printf("usb_probe_result=lockdown_pair_failed\n");
            break;
        }
        if (strcmp(error, "UserDeniedPairing") == 0) {
            printf("lockdown_pair=denied attempt=%u\nusb_probe_result=lockdown_pair_denied\n",
                   attempt);
            break;
        }
        if (strcmp(error, "PairingDialogResponsePending") == 0) {
            if (pending++ == 0) {
                printf("lockdown_pair=waiting_for_trust attempt=%u t_ms=%ld\n", attempt,
                       elapsed_since_start());
                checkpoint("pair_pending");
            }
            monitor_state_detail("trust_iphone",
                                 "On the iPhone, tap Trust, then enter your passcode.");
        } else if (strcmp(error, "PasswordProtected") == 0) {
            if (locked++ == 0) {
                printf("lockdown_pair=iphone_locked attempt=%u t_ms=%ld\n", attempt,
                       elapsed_since_start());
                checkpoint("pair_locked");
            }
            monitor_state_detail("unlock_iphone", "Unlock the iPhone.");
        } else {
            print_safe("lockdown_pair_error", error);
            printf("usb_probe_result=lockdown_pair_failed\n");
            break;
        }
        if (elapsed_since_start() + PAIR_RETRY_MS >= deadline) {
            printf("lockdown_pair=timeout attempts=%u pending=%u locked=%u\n", attempt, pending,
                   locked);
            printf("usb_probe_result=lockdown_pair_timeout\n");
            break;
        }
        lockdown_close();
        pause_ms(PAIR_RETRY_MS);
        if (lockdown_connect() != 0 || lockdown_set_untrusted_buid() != 0) {
            printf("usb_probe_result=lockdown_pair_failed\n");
            break;
        }
    }
    if (result != 0)
        lockdown_close();
    if (attempt > 1)
        printf("lockdown_pair_attempts=%u\n", attempt);
    OPENSSL_cleanse(message, sizeof(message));
    OPENSSL_cleanse(escrow, sizeof(escrow));
    syncplay_pair_record_clear(&record);
    return result;
}

/* USBMUX version, setup, TCP to lockdownd and the two lockdown requests over
 * pipes opened by usbmux_open_pipes. Prints the result line. */
static int usbmux_session(void)
{
    struct syncplay_usbmux_frame frame;
    size_t consumed;
    uint8_t version[SYNCPLAY_USBMUX_VERSION_BYTES];
    static char body[8192];
    char value[128];
    int stale = 0;

    if (syncplay_usbmux_version_request(version, sizeof(version)) == 0 ||
        mux_write(version, sizeof(version)) != 0) {
        printf("usb_probe_result=usbmux_version_failed\n");
        return -1;
    }
    for (;;) {
        int next = mux_next_frame(&frame, &consumed, 5000);

        if (next <= 0) {
            printf("usbmux_version=%s\n", next == 0 ? "no_reply" : "failed");
            printf("usb_probe_result=usbmux_version_failed\n");
            return -1;
        }
        if (frame.protocol == SYNCPLAY_USBMUX_PROTOCOL_VERSION) {
            unsigned major = (unsigned)frame.word8;

            printf("usbmux_version=%u t_ms=%ld\n", major, elapsed_since_start());
            mux_consume(consumed);
            if (major != 2) {
                printf("usb_probe_result=usbmux_version_unsupported\n");
                return -1;
            }
            break;
        }
        mux_consume(consumed);
        if (++stale > 32) {
            printf("usb_probe_result=usbmux_version_failed\n");
            return -1;
        }
    }
    checkpoint("usbmux_version");
    if (mux_send_frame(SYNCPLAY_USBMUX_PROTOCOL_SETUP, (const uint8_t *)"\x07", 1) != 0) {
        printf("usb_probe_result=usbmux_setup_failed\n");
        return -1;
    }

    if (lockdown_connect() != 0) {
        printf("usb_probe_result=lockdown_connect_failed\n");
        return -1;
    }
    printf("lockdown_connect=ok t_ms=%ld\n", elapsed_since_start());
    checkpoint("lockdown_connected");

    if (lockdown_call("QueryType", NULL, body, sizeof(body)) < 0 ||
        syncplay_plist_string(body, strlen(body), "Type", value, sizeof(value)) != 0) {
        printf("usb_probe_result=lockdown_query_failed\n");
        return -1;
    }
    print_safe("lockdown_type", value);
    if (lockdown_call("GetValue", "ProductVersion", body, sizeof(body)) >= 0 &&
        syncplay_plist_string(body, strlen(body), "Value", value, sizeof(value)) == 0)
        print_safe("ios_version", value);
    else
        printf("ios_version=unavailable\n");
    checkpoint("lockdown_queried");
    if (pair_mode)
        return lockdown_pair_flow();
    lockdown_close();
    printf("usb_probe_result=usbmux_query_completed\n");
    return 0;
}

/* The r9 vehicle run detached the handle that selected configuration 6 and
 * then got ENOENT for every configuration 6 interface attach. Revision 10
 * keeps that handle: it first opens the USBMUX pipes through it, and only
 * then tries to attach each announced configuration 6 interface, USBMUX
 * first. */
static int usbmux_query(struct usbd_connection *connection, struct usbd_device *selector)
{
    struct usbd_device *device = NULL;
    int waited, result, opened = 0;

    checkpoint("usbmux_open");
    if (usbmux_interface < 0) {
        printf("usb_probe_result=usbmux_interface_missing\n");
        return -1;
    }
    {
        struct usbd_device *early;
        int early_status;
        long early_t_ms;

        pthread_mutex_lock(&lock);
        early = usbmux_early_device;
        early_status = usbmux_early_status;
        early_t_ms = usbmux_early_t_ms;
        usbmux_early_device = NULL;
        usbmux_target_armed = 0;
        pthread_mutex_unlock(&lock);
        printf("usbmux_callback_attach=%s t_ms=%ld\n",
               early_status == -1 ? "not_attempted" :
               early_status == EOK ? "ok" : strerror(early_status), early_t_ms);
        if (early != NULL) {
            if (usbmux_open_pipes(early, "callback_cfg6") == 0) {
                opened = 1;
                device = early;
            } else {
                usbd_detach(early);
            }
        }
    }
    if (!opened && selector != NULL && usbmux_open_pipes(selector, "selector_handle") == 0)
        opened = 1;
    for (waited = 0; !opened && waited <= 3000; waited += 250) {
        unsigned i, count, pass;

        pthread_mutex_lock(&lock);
        count = insertions < MAX_INSTANCES ? insertions : MAX_INSTANCES;
        pthread_mutex_unlock(&lock);
        /* Pass 0 tries the USBMUX interface, pass 1 every other one. */
        for (pass = 0; pass < 2 && !opened; pass++) {
            for (i = select_first_instance; i < count && !opened; i++) {
                usbd_device_instance_t instance;
                char route[32];
                int status;

                pthread_mutex_lock(&lock);
                instance = instances[i];
                pthread_mutex_unlock(&lock);
                if (instance.config != (_Uint32t)selected_config ||
                    (pass == 0) != (instance.iface == (_Uint32t)usbmux_interface))
                    continue;
                status = usbd_attach(connection, &instance, 0, &device);
                snprintf(route, sizeof(route), "cfg%u/if%u", (unsigned)instance.config,
                         (unsigned)instance.iface);
                if (waited == 0 || status == EOK)
                    printf("usbmux_attach_try=%s gen%u status=%s\n", route,
                           (unsigned)instance.generation, status == EOK ? "ok" : strerror(status));
                if (status != EOK) {
                    device = NULL;
                    continue;
                }
                if (usbmux_open_pipes(device, route) == 0) {
                    opened = 1;
                } else {
                    usbd_detach(device);
                    device = NULL;
                }
            }
        }
        if (!opened)
            pause_ms(250);
    }
    if (!opened) {
        print_usb_events("at_failure", select_first_instance, select_first_removal);
        printf("usb_probe_result=usbmux_attach_failed\n");
        return -1;
    }
    monitor_state("attached");
    result = usbmux_session();
    mux_release();
    if (device != NULL)
        usbd_detach(device);
    return result;
}

int main(int argc, char **argv)
{
    usbd_device_ident_t ident = {
        APPLE_VENDOR, USBD_CONNECT_WILDCARD, USBD_CONNECT_WILDCARD,
        USBD_CONNECT_WILDCARD, USBD_CONNECT_WILDCARD
    };
    usbd_funcs_t funcs = { _USBDI_NFUNCS, on_insertion, on_removal, NULL };
    usbd_connect_parm_t parameters;
    struct usbd_connection *connection = NULL;
    struct usbd_device *device = NULL;
    struct control control;
    struct listing before, after;
    int request_carplay, select_carplay, status, result = 1;
    unsigned seen_insertions, seen_removals;

    if (argc != 2 || (strcmp(argv[1], "--inventory") != 0 &&
                      strcmp(argv[1], "--carplay-request") != 0 &&
                      strcmp(argv[1], "--carplay-select") != 0 &&
                      strcmp(argv[1], "--usbmux-query") != 0 &&
                      strcmp(argv[1], "--lockdown-pair") != 0 &&
                      strcmp(argv[1], "--lockdown-session") != 0 &&
                      strcmp(argv[1], "--carkit-iap2") != 0 &&
                      strcmp(argv[1], "--carkit-identify") != 0 &&
                      strcmp(argv[1], "--carkit-authenticate") != 0 &&
                      strcmp(argv[1], "--carkit-control") != 0 &&
                      strcmp(argv[1], "--carkit-ncm") != 0)) {
        fprintf(stderr, "usage: %s --inventory | --carplay-request | --carplay-select | "
                        "--usbmux-query | --lockdown-pair | --lockdown-session | --carkit-iap2 | "
                        "--carkit-identify | --carkit-authenticate | --carkit-control | "
                        "--carkit-ncm\n",
                argv[0]);
        return 2;
    }
    ncm_mode = strcmp(argv[1], "--carkit-ncm") == 0;
    control_mode = ncm_mode || strcmp(argv[1], "--carkit-control") == 0;
    authenticate = control_mode || strcmp(argv[1], "--carkit-authenticate") == 0;
    identify = authenticate || strcmp(argv[1], "--carkit-identify") == 0;
    iap2_mode = identify || strcmp(argv[1], "--carkit-iap2") == 0;
    session_mode = iap2_mode || strcmp(argv[1], "--lockdown-session") == 0;
    pair_mode = session_mode || strcmp(argv[1], "--lockdown-pair") == 0;
    usbmux_mode = pair_mode || strcmp(argv[1], "--usbmux-query") == 0;
    select_carplay = usbmux_mode || strcmp(argv[1], "--carplay-select") == 0;
    request_carplay = select_carplay || strcmp(argv[1], "--carplay-request") == 0;
    setvbuf(stdout, NULL, _IOLBF, 0);
    clock_gettime(CLOCK_MONOTONIC, &started);
    signal(SIGALRM, on_watchdog);
    /* Revision 29: a player that hangs up must not end the probe. */
    signal(SIGPIPE, SIG_IGN);
    alarm(pair_mode ? SYNCPLAY_USB_PAIR_WATCHDOG_SECONDS : SYNCPLAY_USB_WATCHDOG_SECONDS);
    {
        const char *value = getenv("SYNCPLAY_ALWAYS_ON");

        always_on = value != NULL && strcmp(value, "1") == 0;
        value = getenv("SYNCPLAY_AUDIO");
        audio_enabled = value != NULL && strcmp(value, "1") == 0;
    }
    printf("usb_probe_mode=%s\nusb_probe_revision=66\n",
           ncm_mode ? "carkit_ncm" : control_mode ? "carkit_control" :
           authenticate ? "carkit_authenticate" : identify ? "carkit_identify" :
           iap2_mode ? "carkit_iap2" :
           session_mode ? "lockdown_session" :
           pair_mode ? "lockdown_pair" :
           usbmux_mode ? "usbmux_query" :
           select_carplay ? "carplay_select" : request_carplay ? "carplay_request" : "inventory");
    /* The RSA keys take seconds on the APIM: make them before the iPhone
     * arrives, while nothing waits on the USB side. */
    /* The identity is checked first, so a missing or wrong folder stops the
     * test before keys, USB or Ford are touched. */
    if (authenticate && prepare_identity() != 0) {
        if (mfi_provider_ready)
            syncplay_local_identity_provider_destroy(&mfi_provider);
        return 1;
    }
    if (pair_mode && prepare_pairing() != 0) {
        syncplay_pair_keys_free(pair_keys);
        if (mfi_provider_ready)
            syncplay_local_identity_provider_destroy(&mfi_provider);
        return 1;
    }

    memset(&parameters, 0, sizeof(parameters));
    parameters.vusb = USB_VERSION;
    parameters.vusbd = USBD_VERSION;
    parameters.ident = &ident;
    parameters.funcs = &funcs;
    parameters.connect_wait = USBD_CONNECT_WAIT;
    parameters.evtprio = EVENT_PRIORITY;
    status = usbd_connect(&parameters, &connection);
    usb_connection = connection;
    if (status != EOK) {
        printf("usbd_connect=failed errno=%d (%s)\nusb_probe_result=connect_failed\n",
               status, strerror(status));
        return 1;
    }
    printf("usbd_connect=ok\n");
    checkpoint("connected");
    pthread_mutex_lock(&lock);
    seen_insertions = insertions;
    pthread_mutex_unlock(&lock);
    if (seen_insertions == 0)
        monitor_state("waiting_iphone");

    /* Revision 46: always-on waits for the iPhone as long as it takes, then
     * the watchdog guards the bring-up until the first picture. */
    if (always_on)
        alarm(0);
    /* Revision 59: 20 s at a time in always-on (a day before): the wrapper
     * reconnects, so a USB stack restarted while the car slept is seen. */
    if (!wait_for_insertion(0, always_on ? 20 : INSERTION_WAIT_SECONDS)) {
        printf("apple_device=not_found\nusb_probe_result=no_apple_device\n");
        usbd_disconnect(connection);
        return 1;
    }
    if (always_on)
        alarm(SYNCPLAY_USB_WATCHDOG_SECONDS);
    printf("apple_device=found\n");
    checkpoint("apple_found");
    device = take_early_device("apple");
    if (device == NULL && !always_on) {
        /* Ford already holds every interface: a fresh enumeration is the
         * next chance, so the monitor asks for one replug. */
        monitor_state("replug_iphone");
    }
    /* Revision 60: always-on gives Ford 30 s to let go (r48 saw 7 s); the
     * app asks for a replug only after 8 s of it (attach() says so), not at
     * once: r59 asked at once and a replug in the middle restarted the race. */
    if (device == NULL && attach(connection, 0, &device, "apple",
                                 always_on ? 30000 : ATTACH_WINDOW_MS) != 0) {
        printf("usb_probe_result=attach_failed\n");
        usbd_disconnect(connection);
        return 1;
    }
    checkpoint("attached");
    monitor_state("attached");
    list_descriptors(device, "before", &before);
    printf("before_usbmux=%s\nbefore_ncm=%s\n", before.usbmux ? "listed" : "not_listed",
           before.ncm ? "listed" : "not_listed");

    if (open_control(device, &control) != 0) {
        close_control(&control);
        usbd_detach(device);
        usbd_disconnect(connection);
        printf("usb_probe_result=control_pipe_failed\n");
        return 1;
    }
    read_state(&control);
    checkpoint("state_read");

    /* Revision 60: an iPhone that a dropped session left in CarPlay mode
     * already lists USBMUX and NCM; asking it again re-enumerates nothing
     * (r47's car run: no_reenumeration, then attach_failed until replugged).
     * Go straight to the CarPlay configuration. */
    if (request_carplay && select_carplay && before.ncm && before.usbmux) {
        printf("carplay_request=skipped reason:already_in_carplay_mode\n");
        checkpoint("carplay_mode_already");
        if (ncm_mode)
            read_ncm_function(&control);
        close_control(&control);
        result = select_carplay_configuration(device, &control) == 0 ? 0 : 1;
        if (result == 0 && usbmux_mode)
            result = usbmux_query(connection, device) == 0 ? 0 : 1;
        usbd_detach(device);
        goto finish;
    }

    if (!request_carplay) {
        close_control(&control);
        usbd_detach(device);
        usbd_disconnect(connection);
        printf("usb_probe_result=inventory_completed\n");
        return 0;
    }

    checkpoint("sending_carplay_request");
    monitor_state("request_sent");
    /* Attach to the re-enumerated device from its insertion callback too. */
    arm_early_attach();
    pthread_mutex_lock(&lock);
    seen_insertions = insertions;
    seen_removals = removals;
    pthread_mutex_unlock(&lock);
    {
        const char *reason = "";
        int count = control_in(control.pipe, control.urb, control.buffer,
                               USB_DIRECTION_HOST | USB_TYPE_VENDOR | USB_RECIPIENT_DEVICE,
                               REQUEST_CARPLAY_CONFIGURATION, 0, CARPLAY_CONFIGURATION_INDEX, 1,
                               &reason);

        if (count >= 0)
            printf("carplay_request=answered length=%d byte0=0x%02x\n", count,
                   count > 0 ? (unsigned)control.buffer[0] : 0u);
        else
            printf("carplay_request=rejected reason=%s\n", reason);
    }
    checkpoint("carplay_request_done");
    close_control(&control);
    usbd_detach(device);
    device = NULL;
    checkpoint("detached");

    if (wait_for_insertion(seen_insertions, REENUMERATION_WAIT_SECONDS)) {
        pthread_mutex_lock(&lock);
        printf("reenumeration=observed removals=%u\n", removals - seen_removals);
        pthread_mutex_unlock(&lock);
        checkpoint("reenumerated");
        device = take_early_device("reenumerated");
        if (device != NULL ||
            attach(connection, seen_insertions, &device, "reenumerated",
                   SYNCPLAY_USB_REATTACH_WINDOW_MS) == 0) {
            list_descriptors(device, "after", &after);
            printf("after_usbmux=%s\nafter_ncm=%s\n", after.usbmux ? "listed" : "not_listed",
                   after.ncm ? "listed" : "not_listed");
            if (open_control(device, &control) == 0) {
                read_state(&control);
                if (ncm_mode)
                    read_ncm_function(&control);
            }
            close_control(&control);
            if (select_carplay && after.ncm && after.usbmux) {
                result = select_carplay_configuration(device, &control) == 0 ? 0 : 1;
                /* Keep the handle that selected the configuration until the
                 * USBMUX query is over (see usbmux_query). */
                if (result == 0 && usbmux_mode)
                    result = usbmux_query(connection, device) == 0 ? 0 : 1;
                usbd_detach(device);
            } else {
                usbd_detach(device);
                printf("usb_probe_result=%s\n",
                       after.ncm && after.usbmux ? "carplay_configuration_listed"
                                                 : "carplay_configuration_not_listed");
                result = 0;
            }
        } else {
            printf("usb_probe_result=reattach_failed\n");
        }
    } else {
        printf("reenumeration=not_observed\nusb_probe_result=no_reenumeration\n");
    }
finish:
    if (pause_hook_stopped)
        run_pause_hook("cont");
    usbd_disconnect(connection);
    syncplay_pair_keys_free(pair_keys);
    OPENSSL_cleanse(existing_root_key, sizeof(existing_root_key));
    if (mfi_provider_ready)
        syncplay_local_identity_provider_destroy(&mfi_provider);
    checkpoint("finished");
    return result;
}
