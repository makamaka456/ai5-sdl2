#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nulib.h"
#include "ai5/arc.h"
#include "ai5/cg.h"
#include "ai5/mes.h"
#include "ai5/game.h"
int main(int argc,char**argv){ // kz DIR
  ai5_set_game("kawarazakike");
  char p[600]; snprintf(p,600,"%s/gcc.ARC",argv[1]);
  struct archive *a=archive_open(p,ARCHIVE_RAW); int bad=0,n=0;
  for(unsigned i=0;i<a->files.n;i++){ struct archive_data *d=archive_get(a,a->files.a[i].name); if(!d){bad++;printf("get fail %s\n",a->files.a[i].name);continue;}
    struct cg *cg=cg_load_arcdata(d); n++; if(!cg){bad++;printf("cg fail %s\n",a->files.a[i].name);} else if(i<5) printf("%s %dx%d @%d,%d\n",a->files.a[i].name,cg->metrics.w,cg->metrics.h,cg->metrics.x,cg->metrics.y);}
  printf("gcc: %d decoded, %d bad of %u\n",n-bad,bad,a->files.n);
  snprintf(p,600,"%s/mes.ARC",argv[1]); a=archive_open(p,ARCHIVE_RAW); bad=0; n=0;
  for(unsigned i=0;i<a->files.n;i++){ struct archive_data *d=archive_get(a,a->files.a[i].name); if(!d){bad++;printf("get fail %s\n",a->files.a[i].name);continue;}
    mes_statement_list l=vector_initializer; if(!mes_parse_statements(d->data,d->size,&l)){bad++;printf("parse fail %s\n",a->files.a[i].name);} n++; }
  printf("mes: %d parsed, %d bad\n",n-bad,bad);
  return 0;}
