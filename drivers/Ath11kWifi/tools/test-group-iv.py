#!/usr/bin/env python3
"""Check the rebuilt IV of group frames (tools/prepare-ath11k.sh, dp_rx.c) as mac80211 reads it; needs a staged out/ath11k-src."""
import os
from pathlib import Path
import shutil
import subprocess
os.chdir(Path(__file__).resolve().parents[1])
out = Path('out/group-iv-test'); out.mkdir(parents=True, exist_ok=True)
import re
s=open('out/ath11k-src/dp_rx.c').read()
i=s.index('static void nw_dp_rx_put_crypto_param('); j=s.index('\n}\n',i)+3
fn=s[i:j]
open(out / 'test.c','w').write('''#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint8_t u8; typedef uint32_t u32; typedef uint16_t u16;
#define IEEE80211_CCMP_HDR_LEN 8
#define RX_MPDU_START_INFO12_KEY_ID %s
#define FIELD_GET(m,v) (((v)&(m))>>__builtin_ctz(m))
#define __le32_to_cpu(x) (x)
#define GENMASK(h,l) ((~0u<<(l))&(~0u>>(31-(h))))
enum hal_encrypt_type { HAL_ENCRYPT_TYPE_WEP_40, HAL_ENCRYPT_TYPE_TKIP_NO_MIC, HAL_ENCRYPT_TYPE_TKIP_MIC, HAL_ENCRYPT_TYPE_CCMP_128, HAL_ENCRYPT_TYPE_CCMP_256, HAL_ENCRYPT_TYPE_GCMP_128, HAL_ENCRYPT_TYPE_AES_GCMP_256 };
struct hal_rx_desc { struct { struct { struct { u32 pn[4], info12; } mpdu_start; } qcn9074; } u; };
struct sk_buff { u8 room[64]; struct { struct hal_rx_desc *rx_desc; } cb; };
#define ATH11K_SKB_RXCB(s) (&(s)->cb)
static u8 *skb_push(struct sk_buff *s,int n){(void)n;return s->room;}
struct ops { int (*rx_desc_get_hdr_status)(void); }; static int f(void){return 0;} static int g(void){return 1;}
static const struct ops wcn6750_ops={f}, other_ops={g};
struct ab { struct { const struct ops *hw_ops; } hw_params; }; struct ath11k { struct ab *ab; };
static int ath11k_dp_rx_crypto_param_len(struct ath11k *a,enum hal_encrypt_type e){(void)a;return e==HAL_ENCRYPT_TYPE_WEP_40?4:8;}
%s
int main(void){
  struct ab ab={{&wcn6750_ops}}; struct ath11k ar={&ab}; u8 stored[8]={0};
  for (unsigned key=0;key<4;key++) for (unsigned e=HAL_ENCRYPT_TYPE_TKIP_NO_MIC;e<=HAL_ENCRYPT_TYPE_TKIP_MIC;e++) {
    struct hal_rx_desc d={0}; d.u.qcn9074.mpdu_start.pn[0]=0x44332211; d.u.qcn9074.mpdu_start.pn[1]=0x6655; d.u.qcn9074.mpdu_start.info12=key<<__builtin_ctz(RX_MPDU_START_INFO12_KEY_ID);
    struct sk_buff s={.cb={&d}}; nw_dp_rx_put_crypto_param(&ar,&s,stored,e); const u8 *pos=s.room;
    /* as mac80211 tkip.c ieee80211_tkip_decrypt_data reads it */
    u32 iv16=(pos[0]<<8)|pos[2], iv32=pos[4]|pos[5]<<8|pos[6]<<16|(u32)pos[7]<<24;
    assert(iv16==0x2211 && iv32==0x66554433 && (pos[3]&0x20) && (pos[3]>>6)==key);
  }
  struct hal_rx_desc d={0}; d.u.qcn9074.mpdu_start.pn[0]=5; struct sk_buff s={.cb={&d}};
  nw_dp_rx_put_crypto_param(&ar,&s,stored,HAL_ENCRYPT_TYPE_CCMP_128); assert(s.room[0]==5&&s.room[2]==0);
  stored[0]=9; nw_dp_rx_put_crypto_param(&ar,&s,stored,HAL_ENCRYPT_TYPE_TKIP_MIC); assert(s.room[0]==9&&!s.room[2]); /* a stored IV wins */
  stored[0]=0; ab.hw_params.hw_ops=&other_ops; nw_dp_rx_put_crypto_param(&ar,&s,stored,HAL_ENCRYPT_TYPE_TKIP_MIC); assert(!s.room[2]&&!s.room[3]);
  puts("group IV: TKIP TSC and key id as mac80211 reads them, CCMP unchanged, stored IV kept, other chips untouched passed"); }
''' % (re.search(r'#define RX_MPDU_START_INFO12_KEY_ID\s+(.*)',open('out/ath11k-src/rx_desc.h').read())[1], fn))
subprocess.run([shutil.which('clang'), '-fsanitize=address,undefined', '-g', '-Wall', str(out / 'test.c'), '-o', str(out / 'test')], check=True)
subprocess.run([str(out / 'test')], check=True)
