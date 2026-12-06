/* GunCon 2 USB driver for the PS2 IOP. Protocol facts (IDs, report layout,
 * mode request) were learned from beardypig's Linux guncon2 driver. */
#include <irx.h>
#include <types.h>
#include <intrman.h>
#include <loadcore.h>
#include <sifcmd.h>
#include <stdio.h>
#include <sysclib.h>
#include <thbase.h>
#include <usbd.h>
#include <usbd_macro.h>
#include "guncon2_rpc.h" /* shared with the EE: src/platform/ps2/input */

IRX_ID("guncon2", 1, 0);

#define VID 0x0b9a
#define PID 0x016a
#define MAX_CONSECUTIVE_ERRORS 32

static guncon2_state_t state __attribute__((aligned(16)));
static u8 report[8] __attribute__((aligned(16)));
static u8 modebuf[8] __attribute__((aligned(16)));
static u32 rpc_buf[16] __attribute__((aligned(16)));
static int dev_id = -1, ep_ctrl = -1, ep_int = -1, int_len = 8, bad_run;
static SifRpcDataQueue_t queue;
static SifRpcServerData_t server;

static void on_report(int result, int count, void *arg)
{
    if ((int)arg != dev_id || ep_int < 0)
        return;
    state.last_result = result;
    if (result == USB_RC_OK && count >= 5) {
        memcpy(state.raw, report, 8);
        state.len = count;
        state.seq++;
        bad_run = 0;
    } else {
        state.errors++;
        if (++bad_run > MAX_CONSECUTIVE_ERRORS) {
            state.connected = 0;
            return;
        }
    }
    sceUsbdInterruptTransfer(ep_int, report, int_len, on_report, arg);
}

static void on_mode_sent(int result, int count, void *arg)
{
    (void)count;
    (void)arg;
    if (result != USB_RC_OK)
        state.last_result = result;
}

static int send_mode(u8 mode)
{
    if (ep_ctrl < 0)
        return -1;
    memset(modebuf, 0, sizeof(modebuf));
    modebuf[5] = mode;
    state.mode = mode;
    return sceUsbdControlTransfer(ep_ctrl, USB_DIR_OUT | USB_TYPE_CLASS | USB_RECIP_INTERFACE,
                                  USB_REQ_SET_REPORT, 0x0200, 0, 6, modebuf, on_mode_sent, NULL);
}

static void on_configured(int result, int count, void *arg)
{
    (void)count;
    state.last_result = result;
    if (result != USB_RC_OK || (int)arg != dev_id)
        return;
    send_mode(state.mode);
    bad_run = 0;
    state.connected = 1;
    sceUsbdInterruptTransfer(ep_int, report, int_len, on_report, arg);
}

static int gc2_probe(int id)
{
    UsbDeviceDescriptor *d = sceUsbdScanStaticDescriptor(id, NULL, USB_DT_DEVICE);
    return d != NULL && d->idVendor == VID && d->idProduct == PID && dev_id < 0;
}

static int gc2_connect(int id)
{
    UsbConfigDescriptor *cfg = sceUsbdScanStaticDescriptor(id, NULL, USB_DT_CONFIG);
    UsbEndpointDescriptor *ep;

    if (cfg == NULL)
        return -1;
    ep = sceUsbdScanStaticDescriptor(id, cfg, USB_DT_ENDPOINT);
    while (ep != NULL && !((ep->bEndpointAddress & USB_DIR_IN) &&
                           (ep->bmAttributes & USB_ENDPOINT_XFERTYPE_MASK) == USB_ENDPOINT_XFER_INT))
        ep = sceUsbdScanStaticDescriptor(id, ep, USB_DT_ENDPOINT);
    if (ep == NULL)
        return -1;

    ep_ctrl = sceUsbdOpenPipe(id, NULL);
    ep_int = sceUsbdOpenPipe(id, ep);
    if (ep_ctrl < 0 || ep_int < 0) {
        ep_ctrl = ep_int = -1;
        return -1;
    }
    int_len = ep->wMaxPacketSizeLB < 8 ? ep->wMaxPacketSizeLB : 8;
    dev_id = id;
    return sceUsbdSetConfiguration(ep_ctrl, cfg->bConfigurationValue, on_configured, (void *)id) == USB_RC_OK ? 0 : -1;
}

static int gc2_disconnect(int id)
{
    if (id == dev_id) {
        dev_id = ep_ctrl = ep_int = -1;
        state.connected = 0;
    }
    return 0;
}

static sceUsbdLddOps driver = {NULL, NULL, "guncon2", gc2_probe, gc2_connect, gc2_disconnect};

static void *rpc_handler(int fno, void *data, int size)
{
    int irq;
    (void)size;
    if (fno == GUNCON2_RPC_SETMODE)
        send_mode((u8) * (u32 *)data);
    CpuSuspendIntr(&irq);
    memcpy(data, &state, sizeof(state));
    CpuResumeIntr(irq);
    return data;
}

static void rpc_thread(void *arg)
{
    (void)arg;
    sceSifInitRpc(0);
    sceSifSetRpcQueue(&queue, GetThreadId());
    sceSifRegisterRpc(&server, GUNCON2_RPC_ID, rpc_handler, rpc_buf, NULL, NULL, &queue);
    sceSifRpcLoop(&queue);
}

int _start(int argc, char *argv[])
{
    iop_thread_t t;
    int tid;
    (void)argc;
    (void)argv;

    state.mode = 1;
    t.attr = TH_C;
    t.option = 0;
    t.thread = rpc_thread;
    t.stacksize = 0x1000;
    t.priority = 40;
    tid = CreateThread(&t);
    if (tid < 0)
        return MODULE_NO_RESIDENT_END;
    StartThread(tid, NULL);
    if (sceUsbdRegisterLdd(&driver) != USB_RC_OK)
        printf("guncon2: could not register USB driver\n");
    return MODULE_RESIDENT_END;
}
