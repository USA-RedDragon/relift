#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "disasm.h"
#include "instr-a2xx.h"

static void cf(const instr_cf_t *c)
{
   printf("cf opc=%u", c->opc);
   switch (c->opc) {
   case EXEC:
   case EXEC_END:
   case COND_EXEC:
   case COND_EXEC_END:
   case COND_PRED_EXEC:
   case COND_PRED_EXEC_END:
   case COND_EXEC_PRED_CLEAN:
   case COND_EXEC_PRED_CLEAN_END:
      printf(" address=%u reserved0=%u count=%u yield=%u serialize=%u vc=%u"
             " bool_addr=%u condition=%u address_mode=%u",
             c->exec.address, c->exec.reserved0, c->exec.count,
             c->exec.yeild, c->exec.serialize, c->exec.vc,
             c->exec.bool_addr, c->exec.condition, c->exec.address_mode);
      break;
   case LOOP_START:
   case LOOP_END:
      printf(" address=%u reserved0=%u loop_id=%u reserved1=%u address_mode=%u",
             c->loop.address, c->loop.reserved0, c->loop.loop_id,
             c->loop.reserved1, c->loop.address_mode);
      break;
   case COND_CALL:
   case RETURN:
   case COND_JMP:
      printf(" address=%u reserved0=%u force_call=%u predicated_jmp=%u"
             " reserved1=%u direction=%u bool_addr=%u condition=%u"
             " address_mode=%u",
             c->jmp_call.address, c->jmp_call.reserved0,
             c->jmp_call.force_call, c->jmp_call.predicated_jmp,
             c->jmp_call.reserved1, c->jmp_call.direction,
             c->jmp_call.bool_addr, c->jmp_call.condition,
             c->jmp_call.address_mode);
      break;
   case ALLOC:
      printf(" size=%u reserved0=%llu no_serial=%u buffer_select=%u"
             " alloc_mode=%u",
             c->alloc.size, (unsigned long long)c->alloc.reserved0,
             c->alloc.no_serial, c->alloc.buffer_select, c->alloc.alloc_mode);
      break;
   default:
      break;
   }
   printf("\n");
}

static void alu(const instr_alu_t *a)
{
   printf("alu vector_dest=%u vector_dest_rel=%u low_precision_16b_fp=%u"
          " scalar_dest=%u scalar_dest_rel=%u export_data=%u"
          " vector_write_mask=%u scalar_write_mask=%u vector_clamp=%u"
          " scalar_clamp=%u scalar_opc=%u",
          a->vector_dest, a->vector_dest_rel, a->low_precision_16b_fp,
          a->scalar_dest, a->scalar_dest_rel, a->export_data,
          a->vector_write_mask, a->scalar_write_mask, a->vector_clamp,
          a->scalar_clamp, a->scalar_opc);
   printf(" src1_swiz=%u src2_swiz=%u src3_swiz=%u src1_reg_negate=%u"
          " src2_reg_negate=%u src3_reg_negate=%u pred_select=%u"
          " relative_addr=%u const_1_rel_abs=%u const_0_rel_abs=%u",
          a->src1_swiz, a->src2_swiz, a->src3_swiz, a->src1_reg_negate,
          a->src2_reg_negate, a->src3_reg_negate, a->pred_select,
          a->relative_addr, a->const_1_rel_abs, a->const_0_rel_abs);
   printf(" src1_reg_byte=%u src2_reg_byte=%u src3_reg_byte=%u vector_opc=%u"
          " src1_sel=%u src2_sel=%u src3_sel=%u\n",
          a->src1_reg_byte, a->src2_reg_byte, a->src3_reg_byte, a->vector_opc,
          a->src1_sel, a->src2_sel, a->src3_sel);
}

static void fetch(const instr_fetch_t *f)
{
   if (f->opc == VTX_FETCH) {
      const instr_fetch_vtx_t *v = &f->vtx;
      printf("vtx opc=%u src_reg=%u src_reg_am=%u dst_reg=%u dst_reg_am=%u"
             " must_be_one=%u const_index=%u const_index_sel=%u reserved0=%u"
             " src_swiz=%u dst_swiz=%u format_comp_all=%u num_format_all=%u"
             " signed_rf_mode_all=%u reserved1=%u format=%u reserved2=%u"
             " exp_adjust_all=%u reserved3=%u pred_select=%u stride=%u"
             " offset=%u reserved4=%u pred_condition=%u\n",
             v->opc, v->src_reg, v->src_reg_am, v->dst_reg, v->dst_reg_am,
             v->must_be_one, v->const_index, v->const_index_sel, v->reserved0,
             v->src_swiz, v->dst_swiz, v->format_comp_all, v->num_format_all,
             v->signed_rf_mode_all, v->reserved1, v->format, v->reserved2,
             v->exp_adjust_all, v->reserved3, v->pred_select, v->stride,
             v->offset, v->reserved4, v->pred_condition);
   } else {
      const instr_fetch_tex_t *t = &f->tex;
      printf("tex opc=%u src_reg=%u src_reg_am=%u dst_reg=%u dst_reg_am=%u"
             " fetch_valid_only=%u const_idx=%u tx_coord_denorm=%u src_swiz=%u"
             " dst_swiz=%u mag_filter=%u min_filter=%u mip_filter=%u"
             " aniso_filter=%u arbitrary_filter=%u vol_mag_filter=%u"
             " vol_min_filter=%u use_comp_lod=%u use_reg_lod=%u pred_select=%u"
             " use_reg_gradients=%u sample_location=%u lod_bias=%u unused=%u"
             " dimension=%u offset_x=%u offset_y=%u offset_z=%u"
             " pred_condition=%u\n",
             t->opc, t->src_reg, t->src_reg_am, t->dst_reg, t->dst_reg_am,
             t->fetch_valid_only, t->const_idx, t->tx_coord_denorm,
             t->src_swiz, t->dst_swiz, t->mag_filter, t->min_filter,
             t->mip_filter, t->aniso_filter, t->arbitrary_filter,
             t->vol_mag_filter, t->vol_min_filter, t->use_comp_lod,
             t->use_reg_lod, t->pred_select, t->use_reg_gradients,
             t->sample_location, t->lod_bias, t->unused, t->dimension,
             t->offset_x, t->offset_y, t->offset_z, t->pred_condition);
   }
}

int main(void)
{
   char kind[16];
   uint32_t w[3];
   static uint32_t prog[3 * 64];
   while (scanf("%15s", kind) == 1) {
      if (!strcmp(kind, "prog")) {
         unsigned stage, n, i;
         if (scanf("%u %u", &stage, &n) != 2 || n > 3 * 64)
            return 2;
         for (i = 0; i < n; i++)
            if (scanf("%x", &prog[i]) != 1)
               return 2;
         printf("begin\n");
         fflush(stdout);
         disasm_a2xx(prog, n, 0,
                     stage ? MESA_SHADER_FRAGMENT : MESA_SHADER_VERTEX);
         printf("end\n");
         continue;
      }
      if (scanf("%x %x %x", &w[0], &w[1], &w[2]) != 3)
         return 2;
      if (!strcmp(kind, "cf")) {
         uint8_t b[12];
         instr_cf_t c[2];
         memcpy(b, w, 12);
         memcpy(&c[0], b, 6);
         memcpy(&c[1], b + 6, 6);
         cf(&c[0]);
         cf(&c[1]);
      } else if (!strcmp(kind, "alu")) {
         instr_alu_t a;
         memcpy(&a, w, 12);
         alu(&a);
      } else {
         instr_fetch_t f;
         memcpy(&f, w, 12);
         fetch(&f);
      }
   }
   return 0;
}
