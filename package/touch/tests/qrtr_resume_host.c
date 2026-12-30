// Host test of the router's flow control answer: cc -I.. qrtr_resume_host.c ../QcomQrtr.c
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "QcomQrtr.h"
static unsigned char sent[8][256]; static int n;
static int snd(void*c,const unsigned char*p,unsigned l){(void)c;memcpy(sent[n++],p,l);return 0;}
static int got; static void rx(void*c,QcomQrtr*q,uint32_t a,uint32_t b,uint32_t d,const uint8_t*p,uint32_t l){(void)c;(void)q;(void)a;(void)b;(void)d;(void)p;(void)l;got++;}
static void p32(unsigned char*p,unsigned v){p[0]=v;p[1]=v>>8;p[2]=v>>16;p[3]=v>>24;}
int main(void){QcomQrtr q;memset(&q,0,sizeof q);qcom_qrtr_init(&q,1,snd,0);qcom_qrtr_add_service(&q,9,1,0x4003,rx,0);
 unsigned char k[36]={0};p32(k,1);p32(k+4,1);p32(k+8,5);p32(k+12,0x16);p32(k+20,4);p32(k+24,1);p32(k+28,0x4003);
 assert(!qcom_qrtr_receive(&q,k,36)&&got==1&&n==0);p32(k+16,1);assert(!qcom_qrtr_receive(&q,k,36)&&got==2&&n==1&&q.resumes_sent==1);
 unsigned char*s=sent[0];assert(s[4]==7&&s[32]==7&&s[36]==1&&s[40]==3&&s[41]==0x40);puts("PASS resume names our node 1 port 0x4003");}
