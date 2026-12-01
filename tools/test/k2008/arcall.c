#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nulib.h"
#include "ai5/arc.h"
#include "ai5/game.h"
int main(int argc,char**argv){ // arcall ARC OUTDIR RAW(0/1)
  ai5_set_game("nonomura");
  struct archive *a=archive_open(argv[1],atoi(argv[3])?2:0);
  if(!a){puts("open fail");return 1;}
  char p[600]; int bad=0;
  for(unsigned i=0;i<a->files.n;i++){
    struct archive_data *d=archive_get(a,a->files.a[i].name);
    if(!d){bad++;continue;}
    snprintf(p,600,"%s/%s",argv[2],a->files.a[i].name);
    FILE*f=fopen(p,"wb");fwrite(d->data,1,d->size,f);fclose(f);
  }
  printf("%u files, %d bad\n",a->files.n,bad);return 0;}
