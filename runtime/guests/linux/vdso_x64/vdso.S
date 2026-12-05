        .text
        .globl __vdso_clock_gettime
        .type __vdso_clock_gettime, @function
        .align 16
__vdso_clock_gettime:
        movl $228, %eax
        syscall
        ret
        .size __vdso_clock_gettime, . - __vdso_clock_gettime
        .globl __vdso_gettimeofday
        .type __vdso_gettimeofday, @function
        .align 16
__vdso_gettimeofday:
        movl $96, %eax
        syscall
        ret
        .size __vdso_gettimeofday, . - __vdso_gettimeofday
        .globl __vdso_time
        .type __vdso_time, @function
        .align 16
__vdso_time:
        movl $201, %eax
        syscall
        ret
        .size __vdso_time, . - __vdso_time
        .globl __vdso_clock_getres
        .type __vdso_clock_getres, @function
        .align 16
__vdso_clock_getres:
        movl $229, %eax
        syscall
        ret
        .size __vdso_clock_getres, . - __vdso_clock_getres
        .weak clock_gettime
        .set clock_gettime, __vdso_clock_gettime
        .weak gettimeofday
        .set gettimeofday, __vdso_gettimeofday
        .weak time
        .set time, __vdso_time
        .weak clock_getres
        .set clock_getres, __vdso_clock_getres
