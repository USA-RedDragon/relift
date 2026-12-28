#include <stdint.h>
extern uint64_t teak_regs[102];
uint16_t teak_program_read(uint32_t addr);
void teak_program_write(uint32_t addr, uint16_t value);
uint16_t teak_read_if(unsigned active, uint16_t addr);
void teak_store_if(unsigned active, uint16_t addr, uint16_t value);
void teak_check_loop(unsigned invalid);
void teak_check_minus_modulo(unsigned unsupported);
uint16_t teak_data_read(uint16_t address);
void teak_data_write(uint16_t address, uint16_t value);
extern uint32_t teak_irq_return, teak_irq_vector;
