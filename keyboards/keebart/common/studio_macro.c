#include "quantum.h"
#include "vial.h"
#include "dynamic_keymap.h"
#include "usb_device_state.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "hardware/structs/sio.h"
#include "macro_store.h"
#include "macro_restore.h"
#include "studio_macro.h"
#include "studio_reset.h"
#include "device_name.h"
#include "locales/locale.h"
#include "locales/qmk.h"
#include <string.h>
#define BASE 0x1f4000U
_Static_assert(KN_RECORD==KM_NAME_BYTES,"Name metadata ABI changed");
_Static_assert(BASE+2*KM_SLOT_SIZE==0x1f8000U,"Macro and lighting partitions must not overlap");
static uint8_t active[KM_BYTES],staged[KM_BYTES];
static bool initialized,staging;
static int selected=-1;
static struct km_vm vm;
static uint32_t last_clock, stage_at;
static int64_t clock_ms;
static const uint8_t *read_slot(unsigned n){return (const uint8_t *)(XIP_BASE+BASE+n*KM_SLOT_SIZE);}
static bool erase_slot(unsigned n){
    if(n>1 || sio_hw->cpuid)return false;
    chSysLock();uint32_t irq=save_and_disable_interrupts();flash_range_erase(BASE+n*KM_SLOT_SIZE,KM_SLOT_SIZE);restore_interrupts(irq);chSysUnlock();
    for(unsigned i=0;i<KM_SLOT_SIZE;i++)if(read_slot(n)[i]!=255)return false;
    return true;
}
static bool program(unsigned n,unsigned offset,const uint8_t *page){
    if(n>1 || offset+KM_PAGE_SIZE>KM_SLOT_SIZE || offset%KM_PAGE_SIZE || sio_hw->cpuid)return false;
    chSysLock();uint32_t irq=save_and_disable_interrupts();flash_range_program(BASE+n*KM_SLOT_SIZE+offset,page,KM_PAGE_SIZE);restore_interrupts(irq);chSysUnlock();
    return !memcmp(read_slot(n)+offset,page,KM_PAGE_SIZE);
}
static const struct km_storage storage={read_slot,erase_slot,program};
static void init(void){if(initialized)return;selected=km_store_select(&storage);if(selected>=0)memcpy(active,read_slot(selected)+12,KM_BYTES);initialized=true;}
const uint8_t *ksm_name_record(void){init();if(selected<0)return NULL;const uint8_t *p=read_slot(selected)+KM_SLOT_SIZE-KM_PAGE_SIZE;return kn_valid(p,KN_RECORD)?p:NULL;}
bool ksm_save_name(const uint8_t *p){init();if(staging || !kn_valid(p,KN_RECORD))return false;if(!km_store_save_full(&storage,selected,active,p,ksl_qmk_persisted_locale()))return false;selected=selected==0?1:0;ksl_qmk_persisted();return true;}
uint32_t ksm_locale_generation(void){init();return selected<0?0:km_store_generation(read_slot(selected));}
const uint8_t *ksm_locale_record(void){init();return selected<0?NULL:read_slot(selected)+KM_LOCALE_OFFSET;}
bool ksm_save_locale(const uint8_t *p){init();if(staging||vm.active||!ksl_valid(p))return false;if(!km_store_save_full(&storage,selected,active,NULL,p))return false;selected=selected==0?1:0;return true;}
static uint8_t mod_refs[8];
static void emit(void *ctx,uint16_t code,bool down){
    (void)ctx;
    if(ksl_qmk_code(code,down))return;
    if((code&0xfff0)==0x5200||(code&0xfff0)==0x5240||(code&0xfff0)==0x5260||(code&0xfff0)==0x5280){
        uint8_t layer=code&15;
        if(layer>=dynamic_keymap_get_layer_count())return;
        if((code&0xfff0)==0x5200){if(down)layer_move(layer);}
        else if((code&0xfff0)==0x5240){if(down)default_layer_set((layer_state_t)1<<layer);}
        else if((code&0xfff0)==0x5260){if(down)layer_invert(layer);}
        else{
#ifndef NO_ACTION_ONESHOT
            if(keymap_config.oneshot_enable){if(down)set_oneshot_layer(layer,ONESHOT_START);else clear_oneshot_layer_state(ONESHOT_PRESSED);}
            else
#endif
            {if(down)layer_on(layer);else layer_off(layer);}
        }
        return;
    }
    uint8_t key=code & 255, mods=(code >> 8) & 15;
    if(code & 0x1000)mods <<= 4;
    if(key>=0xe0 && key<=0xe7){mods |= 1 << (key-0xe0);key=0;}
    uint8_t next=0;
    for(unsigned i=0;i<8;i++){
        if(mods & (1<<i)){if(down)mod_refs[i]++;else if(mod_refs[i])mod_refs[i]--;}
        if(mod_refs[i])next |= 1<<i;
    }
    ksl_qmk_macro_mods(next);
    if(key){if(down)register_code(key);else unregister_code(key);}else send_keyboard_report();
}
void ksm_read(uint16_t offset,uint16_t size,uint8_t *out){init();if((uint32_t)offset+size<=KM_BYTES)memcpy(out,(staging?staged:active)+offset,size);else memset(out,0,size);}
void ksm_write(uint16_t offset,uint16_t size,const uint8_t *data){
    if(vial_unlock_in_progress || (!vial_unlocked && !ks_restore_available()))return;
    init();if((uint32_t)offset+size>KM_BYTES || !size)return;
    if(offset==KM_BYTES-1 && size==1 && data[0]==255){km_cancel(&vm,emit,NULL);memcpy(staged,active,KM_BYTES);staging=true;}
    if(!staging)return;
    stage_at=timer_read32();
    memcpy(staged+offset,data,size);
    if(offset+size==KM_BYTES && !staged[KM_BYTES-1]){
        if(!vial_unlocked && !ks_restore_matches(staged,KM_BYTES)){staging=false;return;}
        if(km_store_save_full(&storage,selected,staged,NULL,ksl_qmk_persisted_locale())){selected=selected==0?1:0;memcpy(active,staged,KM_BYTES);ksl_qmk_persisted();ks_restore_consumed();}
        staging=false;
    }
}
// The peer has no independent USB unlock. Inherit only the active, authorized
// factory-reset erase phase; ordinary macro writes still require physical unlock.
bool ksm_reset(void){if(!ksr_reset_erasing() || vial_unlock_in_progress)return false;init();km_cancel(&vm,emit,NULL);staging=false;if(!erase_slot(0)||!erase_slot(1))return false;selected=-1;memset(active,0,sizeof(active));return true;}
void ksm_start(uint8_t id){init();if(!staging)km_start(&vm,active,KM_BYTES,id,clock_ms,emit,NULL);}
void ksm_abort(void){staging=false;}
void ksm_task(void){
    uint32_t now=timer_read32();clock_ms+=(uint32_t)(now-last_clock);last_clock=now;
    if(staging && (uint32_t)(now-stage_at)>10000)ksm_abort();
    if(usb_device_state_get_configure_state()!=USB_DEVICE_STATE_CONFIGURED){km_cancel(&vm,emit,NULL);ksm_abort();}else{
        vm.step_ms=ksl_qmk_macro_delay();
        // Wait for the previous Unicode sequence before advancing the macro.
        km_tick_text(&vm,clock_ms,emit,ksl_qmk_text,NULL);
    }
}
bool ksm_key(uint16_t code,bool down){if(code==KC_ESC && down && (vm.active || vm.held_count)){km_cancel(&vm,emit,NULL);return false;}return true;}

bool ksm_running(void){return vm.active;}
const uint8_t *ksm_active_bytes(void){init();return active;}
bool ksm_busy(void){return staging || vm.active;}
bool ksm_commit_peer(const uint8_t *bytes){
    if(is_keyboard_master() || vial_unlock_in_progress || ksr_reset_busy() || staging || vm.active || !bytes)return false;
    init();
    if(!km_valid(bytes,KM_BYTES,KM_COUNT))return false;
    if(memcmp(active,bytes,KM_BYTES)==0)return true;
    if(!km_store_save_full(&storage,selected,bytes,NULL,ksl_qmk_persisted_locale()))return false;
    selected=selected==0?1:0;memcpy(active,bytes,KM_BYTES);ksl_qmk_persisted();return true;
}
