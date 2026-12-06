// 하원기가 대본(mes.ARC)의 시스템 명령을 원래 번호로 출력. 사용: kawarazaki_mesraw mes.ARC > raw.txt
// 빌드: gcc kawarazaki_mesraw.c -I subprojects/libai5/include -I subprojects/libai5/nulib/include build/subprojects/libai5/libai5.a <libnulib.a> -lpng -lz -lm
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nulib.h"
#include "nulib/port.h"
#include "ai5/arc.h"
#include "ai5/mes.h"
#include "ai5/game.h"
int main(int argc,char**argv){
  ai5_set_game("kawarazakike");
  struct archive *a=archive_open(argv[1],ARCHIVE_RAW);
  struct port pt; port_file_init(&pt,stdout);
  for(unsigned i=0;i<a->files.n;i++){ struct archive_data *d=archive_get(a,a->files.a[i].name);
    mes_statement_list l=vector_initializer; if(!mes_parse_statements(d->data,d->size,&l)) continue;
    struct mes_statement *s; vector_foreach(s,l){
      int op=s->aiw_op;
      if((op>=0x14&&op<=0x34&&op!=0x20+0&&0)||0){}
      switch(op){case 0x02:case 0x0e:case 0x0f:case 0x15:case 0x16:case 0x20:case 0x21:case 0x22:case 0x23:case 0x24:case 0x25:case 0x26:case 0x27:case 0x28:case 0x29:case 0x2a:case 0x2b:case 0x2c:case 0x2d:case 0x2e:case 0x2f:case 0x30:case 0x31:case 0x32:case 0x33:case 0x34:
        port_printf(&pt,"%s\tOP%02x",a->files.a[i].name,op); mes_parameter_list_print(s->CALL.params,&pt); port_puts(&pt,"\n"); break;
      case 0x0c: port_printf(&pt,"%s\tSYSVAR[%u]=",a->files.a[i].name,s->SET_VAR_CONST.var_no); mes_expression_list_print(s->SET_VAR_CONST.val_exprs,&pt); port_puts(&pt,"\n");break;
      case 0x35: port_printf(&pt,"%s\tOP35 %u %u\n",a->files.a[i].name,s->AIW_0x35.a,s->AIW_0x35.b);break;
      case 0x37: case 0xfe: port_printf(&pt,"%s\tOP%02x\n",a->files.a[i].name,op);break;
      }}}
  port_flush(&pt); return 0;}
