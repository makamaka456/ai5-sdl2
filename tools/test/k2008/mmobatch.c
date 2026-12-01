#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <dirent.h>
#include "nulib.h"
#include "ai5/lzss.h"
int main(int c,char**v){ // dir
  DIR*d=opendir(v[1]);struct dirent*e;int ok=0,bad=0;char p[600];
  while((e=readdir(d))){ if(!strstr(e->d_name,".MMO"))continue;
    snprintf(p,600,"%s/%s",v[1],e->d_name);FILE*f=fopen(p,"rb");fseek(f,0,2);long n=ftell(f);fseek(f,0,0);uint8_t*b=malloc(n);fread(b,1,n,f);fclose(f);
    size_t out=0;uint8_t*o=lzss_decompress(b+0x28,n-0x28,&out);
    if(!o){printf("FAIL %s\n",e->d_name);bad++;continue;}
    strcat(p,".bin");f=fopen(p,"wb");fwrite(o,1,out,f);fclose(f);ok++;
    printf("%s %zu\n",e->d_name,out);}
  fprintf(stderr,"ok=%d bad=%d\n",ok,bad);}
