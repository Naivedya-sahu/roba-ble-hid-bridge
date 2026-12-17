/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <stdatomic.h>
#include "../../firmware/m1-hogp/src/bridge_usb.c"

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static struct device devices[2] = {{0}, {1}};
static const struct hid_ops *ops[2];
static void (*status_cb)(enum usb_dc_status_code, const unsigned char *);
static atomic_int scheduled;
static int busy, write_error, inject_release, immediate_complete, inject_reset;
static unsigned int writes[2];
static uint8_t wire[2][4096][8];
static unsigned int lengths[2][4096];
static bool pending[2];
static unsigned int registered, init_count;
k_spinlock_key_t k_spin_lock(struct k_spinlock *l) { (void)l; assert(!pthread_mutex_lock(&mutex)); return 0; }
void k_spin_unlock(struct k_spinlock *l, k_spinlock_key_t k) { (void)l; (void)k; assert(!pthread_mutex_unlock(&mutex)); }
int k_work_reschedule(struct k_work_delayable *w, int d) { (void)w; (void)d; scheduled = 1; return 0; }
const struct device *device_get_binding(const char *n) { return !strcmp(n,"HID_0") ? &devices[0] : !strcmp(n,"HID_1") ? &devices[1] : NULL; }
bool device_is_ready(const struct device *d) { return d != NULL; }
void usb_hid_register_device(const struct device *d, const uint8_t *desc, size_t n, const struct hid_ops *o)
{ assert(desc && n); ops[d->index] = o; ++registered; }
int usb_hid_set_proto_code(const struct device *d, uint8_t p) { assert(p == d->index + 1); return 0; }
int usb_hid_init(const struct device *d) { assert(ops[d->index]); ++init_count; return 0; }
int usb_enable(void (*cb)(enum usb_dc_status_code, const unsigned char *)) { assert(registered == 2 && init_count == 2); status_cb=cb; return 0; }
int hid_int_ep_write(const struct device *d, const uint8_t *data, uint32_t n, uint32_t *ret)
{
    unsigned int i=d->index;
    /* Acquiring the application lock here catches driver calls under spinlock. */
    k_spinlock_key_t k=k_spin_lock(&state_lock); k_spin_unlock(&state_lock,k);
    if (busy) { --busy; return -EAGAIN; }
    if (write_error) return write_error;
    assert(!pending[i]); assert(writes[i]<4096);
    memcpy(wire[i][writes[i]],data,n); lengths[i][writes[i]++]=n; pending[i]=true;
    if (ret) *ret=n;
    if (inject_release) { inject_release=0; bridge_usb_release(); }
    if (inject_reset) {
        inject_reset=0; status_cb(USB_DC_RESET,NULL);
        pending[0]=pending[1]=false; status_cb(USB_DC_CONFIGURED,NULL);
    }
    if (immediate_complete) { pending[i]=false; ops[i]->int_in_ready(d); }
    return 0;
}
static void step(void) { if(atomic_exchange(&scheduled,0)) { tx_work.work.handler(&tx_work.work); } }
static void complete(unsigned int i) { if(pending[i]) { pending[i]=false; ops[i]->int_in_ready(&devices[i]); } }
static void drain(void) { for(int n=0;n<256;n++) { step(); complete(0); complete(1); } }
static void fresh(void) { status_cb(USB_DC_RESET,NULL); pending[0]=pending[1]=false; status_cb(USB_DC_CONFIGURED,NULL); drain(); memset(writes,0,sizeof writes); }
static void neutral(unsigned int i,unsigned int pos) { for(unsigned int j=0;j<lengths[i][pos];j++) assert(wire[i][pos][j]==0); }
static void descriptor_check(const uint8_t *desc, size_t size, unsigned int input, unsigned int output)
{
    unsigned int bits=0, count=0, in=0, out=0, page=0, usage_max=0, logical_max=0;
    for(size_t p=0;p<size;) {
        uint8_t tag=desc[p++]; unsigned int n=tag&3U, value=0;
        if(n==3) n=4;
        assert(p+n<=size && tag!=0xfe);
        for(unsigned int j=0;j<n;j++) value|=(unsigned int)desc[p++]<<(8*j);
        assert((tag&0xfcU)!=0x84U); /* no Report ID item */
        switch(tag&0xfcU) {
        case 0x04: page=value; break;
        case 0x28: usage_max=value; break;
        case 0x24: logical_max=value; break;
        case 0x74: bits=value; break;
        case 0x94: count=value; break;
        case 0x80:
            if (page == 7 && (value & 3U) == 0) {
                assert(usage_max == 0xdd && logical_max == 0xdd);
            }
            in+=bits*count; break;
        case 0x90: out+=bits*count; break;
        default: break;
        }
    }
    assert(in==input && out==output);
}
static atomic_bool producer_done;
static void *produce(void *unused)
{
    (void)unused;
    const uint8_t kb[8]={0,0,5}, m[4]={1,2,3,4};
    for(unsigned int n=0;n<1000;n++) {
        (void)bridge_usb_forward(2,kb,8);
        (void)bridge_usb_forward(1,m,4);
        if(n%17==0) bridge_usb_release();
    }
    producer_done=true;
    return NULL;
}
int main(void)
{
    uint8_t kb[8]={2,0,4,0,0,0,0,0}, mouse[4]={3,0x80,0x7f,0xff};
    assert(!bridge_usb_forward(2,kb,8)); assert(bridge_usb_passkey(1)==-ENODEV);
    assert(bridge_usb_init()==0); assert(!bridge_usb_forward(2,kb,8)); fresh();
    assert(bridge_usb_init()==-EALREADY);
    descriptor_check(keyboard_desc,sizeof keyboard_desc,64,8);
    descriptor_check(mouse_desc,sizeof mouse_desc,32,0);
    assert(!bridge_usb_forward(3,kb,8)); assert(!bridge_usb_forward(2,kb,7)); assert(!bridge_usb_forward(1,NULL,4));
    assert(bridge_usb_forward(2,kb,8)); assert(bridge_usb_forward(1,mouse,4)); drain();
    assert(writes[0]==1 && writes[1]==1); assert(lengths[0][0]==8 && lengths[1][0]==4);
    assert(!memcmp(wire[0][0],kb,8) && !memcmp(wire[1][0],mouse,4));
    ops[1]->protocol_change(&devices[1],0); ops[0]->protocol_change(&devices[0],0);
    assert(bridge_usb_forward(1,mouse,4)); assert(bridge_usb_forward(2,kb,8)); drain();
    assert(lengths[1][1]==3 && lengths[0][1]==8);
    ops[0]->protocol_change(&devices[0],1); assert(bridge_usb_forward(1,mouse,4)); drain(); assert(lengths[1][2]==3);
    ops[1]->protocol_change(&devices[1],1); ops[1]->protocol_change(&devices[1],99);
    assert(bridge_usb_forward(1,mouse,4)); drain(); assert(lengths[1][3]==4);
    struct usb_setup_packet setup={.wValue=0x100,.wLength=64}; int32_t len=64; uint8_t *data=NULL;
    assert(ops[1]->get_report(&devices[1],&setup,&len,&data)==0 && len==4);
    assert(data[0]==3 && data[1]==0 && data[2]==0 && data[3]==0);
    setup.wLength=1; assert(ops[0]->get_report(&devices[0],&setup,&len,&data)==0 && len==1);
    setup.wValue=0x101; assert(ops[0]->get_report(&devices[0],&setup,&len,&data)==-ENOTSUP);
    setup.wValue=0x200; setup.wLength=1; len=1; uint8_t led=0xff; data=&led;
    assert(ops[0]->set_report(&devices[0],&setup,&len,&data)==0);
    assert(ops[0]->get_report(&devices[0],&setup,&len,&data)==0 && len==1 && data[0]==31);
    assert(ops[1]->set_report(&devices[1],&setup,&len,&data)==-ENOTSUP);
    len=0; assert(ops[0]->set_report(&devices[0],&setup,&len,&data)==-ENOTSUP);
    assert(ops[0]->get_report(&devices[0],NULL,&len,&data)==-ENOTSUP);
    fresh(); busy=2; assert(bridge_usb_forward(1,mouse,4)); step(); step(); assert(writes[1]==0); step(); assert(writes[1]==1); drain(); assert(writes[1]==1);
    fresh(); write_error=-EIO; assert(bridge_usb_forward(2,kb,8)); step(); assert(writes[0]==0); write_error=0; drain(); assert(writes[0]==1);
    fresh(); immediate_complete=1; assert(bridge_usb_forward(1,mouse,4)); drain(); immediate_complete=0; assert(writes[1]==1);
    fresh(); assert(bridge_usb_passkey(120)==0); drain(); assert(writes[0]==12);
    const uint8_t digits[6]={0x27,0x27,0x27,0x1e,0x1f,0x27};
    for(int i=0;i<6;i++) { assert(wire[0][2*i][2]==digits[i]); neutral(0,2*i+1); }
    assert(bridge_usb_passkey(1000000)==-EINVAL);
    fresh(); for(int i=0;i<21;i++) assert(bridge_usb_forward(2,kb,8)); assert(bridge_usb_passkey(123456)==-ENOSPC); drain(); assert(writes[0]==21);
    fresh(); for(int i=0;i<20;i++) assert(bridge_usb_forward(2,kb,8)); assert(bridge_usb_passkey(999999)==0); drain(); assert(writes[0]==32); neutral(0,31);
    fresh(); for(unsigned int i=0;i<32;i++) assert(bridge_usb_forward(2,kb,8));
    uint8_t zero[8]={0}; assert(!bridge_usb_forward(2,zero,8)); drain(); assert(writes[0]==33); neutral(0,32);
    fresh(); for(int i=0;i<32;i++) assert(bridge_usb_forward(1,mouse,4));
    assert(!bridge_usb_forward(1,zero,4)); assert(bridge_usb_forward(2,kb,8)); drain();
    assert(writes[1]==33 && writes[0]==1); neutral(1,32);
    fresh(); assert(bridge_usb_forward(2,kb,8)); step(); assert(pending[0]);
    for(int i=0;i<32;i++) { assert(bridge_usb_forward(2,kb,8)); }
    bridge_usb_release(); drain(); assert(writes[0]==2); neutral(0,1);
    fresh(); inject_release=1; assert(bridge_usb_forward(2,kb,8)); drain(); assert(writes[0]==2); neutral(0,1);
    fresh(); inject_reset=1; assert(bridge_usb_forward(1,mouse,4)); drain(); assert(writes[1]==2); neutral(1,1);
    fresh(); assert(bridge_usb_forward(2,kb,8)); assert(bridge_usb_forward(1,mouse,4));
    status_cb(USB_DC_RESET,NULL); status_cb(USB_DC_CONFIGURED,NULL); drain();
    assert(writes[0]==1 && writes[1]==1); neutral(0,0); neutral(1,0);
    fresh(); assert(bridge_usb_forward(2,kb,8)); status_cb(USB_DC_SUSPEND,NULL); assert(!bridge_usb_forward(1,mouse,4)); step(); assert(writes[0]==0);
    status_cb(USB_DC_RESUME,NULL); drain(); assert(writes[0]==1);
    status_cb(USB_DC_DISCONNECTED,NULL); assert(!bridge_usb_forward(2,kb,8)); assert(bridge_usb_passkey(1)==-ENODEV);
    status_cb(USB_DC_CONFIGURED,NULL); drain(); neutral(0,writes[0]-1); neutral(1,writes[1]-1);
    fresh(); pthread_t producer; assert(!pthread_create(&producer,NULL,produce,NULL));
    while(!producer_done) { step(); complete(0); complete(1); }
    assert(!pthread_join(producer,NULL)); bridge_usb_release(); drain();
    assert(writes[0] && writes[1]); neutral(0,writes[0]-1); neutral(1,writes[1]-1);
    puts("native USB conversion, protocol, queues, retries, passkey, release and reconnect checks passed");
    return 0;
}
