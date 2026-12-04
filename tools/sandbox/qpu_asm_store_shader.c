#include <stdio.h>
#include <string.h>
#include "util/macros.h"
#include "broadcom/common/v3d_device_info.h"
#include "broadcom/qpu/qpu_disasm.h"
#include "broadcom/qpu/qpu_instr.h"
static struct v3d_device_info dev = { .ver = 42 };
static struct v3d_qpu_instr nop(void){ struct v3d_qpu_instr i; memset(&i,0,sizeof i); i.type=V3D_QPU_INSTR_TYPE_ALU;
 i.alu.add.op=V3D_QPU_A_NOP; i.alu.add.waddr=V3D_QPU_WADDR_NOP; i.alu.add.magic_write=true;
 i.alu.mul.op=V3D_QPU_M_NOP; i.alu.mul.waddr=V3D_QPU_WADDR_NOP; i.alu.mul.magic_write=true; return i; }
static void emit(struct v3d_qpu_instr *i){ uint64_t p=0; if(!v3d_qpu_instr_pack(&dev,i,&p)){printf("PACK FAIL\n");return;}
 struct v3d_qpu_instr u; if(!v3d_qpu_instr_unpack(&dev,p,&u)){printf("UNPACK FAIL %016llx\n",(unsigned long long)p);return;}
 printf("0x%016llx  ",(unsigned long long)p); v3d_qpu_dump(&dev,&u); printf("\n"); }
int main(void){
 struct v3d_qpu_instr i;
 i=nop(); i.sig.ldunif=true; emit(&i);                                   /* r5 = unif0 (addr) */
 i=nop(); i.sig.ldunif=true; i.alu.add.op=V3D_QPU_A_OR; i.alu.add.a=V3D_QPU_MUX_R5; i.alu.add.b=V3D_QPU_MUX_R5; i.alu.add.waddr=0; i.alu.add.magic_write=false; emit(&i); /* rf0=r5; r5=unif1 */
 i=nop(); i.alu.add.op=V3D_QPU_A_OR; i.alu.add.a=V3D_QPU_MUX_R5; i.alu.add.b=V3D_QPU_MUX_R5; i.alu.add.waddr=V3D_QPU_WADDR_TMUD; i.alu.add.magic_write=true; emit(&i);
 i=nop(); i.raddr_a=0; i.alu.add.op=V3D_QPU_A_OR; i.alu.add.a=V3D_QPU_MUX_A; i.alu.add.b=V3D_QPU_MUX_A; i.alu.add.waddr=V3D_QPU_WADDR_TMUA; i.alu.add.magic_write=true; emit(&i);
 i=nop(); i.alu.add.op=V3D_QPU_A_TMUWT; emit(&i);
 i=nop(); i.sig.thrsw=true; emit(&i);
 i=nop(); emit(&i);
 i=nop(); emit(&i);
 return 0; }
