#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "png.h"
int main(int argc,char**argv){
  FILE*f=fopen(argv[1],"rb"); fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET);
  uint8_t*b=malloc(n); fread(b,1,n,f); fclose(f);
  int mw=atoi(argv[2]), mh=atoi(argv[3]);
  img_t im; int r=img_decode(b,n,mw,mh,0xFFFFFF,&im);
  printf("%s rc=%d",argv[1],r);
  if(r==0){ printf(" src=%dx%d out=%dx%d trunc=%d\n",im.src_w,im.src_h,im.w,im.h,im.truncated);
    FILE*o=fopen(argv[4],"wb"); fprintf(o,"P6\n%d %d\n255\n",im.w,im.h);
    for(int i=0;i<im.w*im.h;i++){uint8_t p=im.px[i]; uint8_t c[3]={(p&3)*85,((p>>2)&3)*85,((p>>4)&3)*85}; fwrite(c,1,3,o);} fclose(o); free(im.px);}
  else printf(" (%s)\n",img_error_text(r));
  return 0;}
