// SPDX-License-Identifier: GPL-2.0
/*
 * S-Boot wrapper for the SM-T515 test kernel.
 *
 * Samsung's bootloader (S-Boot) loads the "kernel" of a boot image and jumps
 * to it with its own device tree, built from the dt/dtbo partitions for the
 * Samsung 4.4 kernel. A mainline kernel needs its own device tree, and the
 * dt partition must stay as it is for Android. So this wrapper sits where
 * S-Boot expects the kernel, and:
 *
 *   1. switches the display controller (DECON-F) to refresh the panel by
 *      itself, so what the kernel draws into the framebuffer reaches the
 *      screen (the same register write as uniLoader's gta3xl board);
 *   2. paints a band at the top of the screen: green, with 32 squares
 *      showing the address S-Boot loaded us at (white = 1, grey = 0, most
 *      significant bit on the left). If the screen stays like that, the
 *      wrapper ran but the kernel did not get as far as its console;
 *   3. copies the kernel Image to PAYLOAD (2 MB aligned, as arm64 needs)
 *      and the device tree to DTB_ADDR;
 *   4. jumps to the kernel with x0 = our device tree (arm64 boot protocol).
 *
 * Position independent: it does not depend on where S-Boot loads it. The
 * copies are overlap-safe. With -DNO_DISPLAY (QEMU tests) steps 1-2 are left
 * out.
 *
 * Build: see build.sh (DTB_FILE and IMAGE_FILE are passed with -D).
 */

#define PAYLOAD		0x90000000	/* kernel Image */
#define DTB_ADDR	0x8f000000	/* device tree, 16 MB below the kernel */

#define DECON_F_TRIG	0x14860070	/* DECON-F HW_SW_TRIG_CONTROL */
#define DECON_F_TRIG_HW	0x1281		/* hardware (continuous) trigger */
#define FB		0xec000000
#define FB_W		1200
#define BAND_ROWS	64
#define SQ		32		/* square size, px */
#define SQ_STEP		36		/* square pitch, px */
#define SQ_X0		24
#define SQ_Y0		16
#define GREEN		0xff00a000
#define WHITE		0xffffffff
#define GREY		0xff404040

	.text
	.globl	_start
_start:
#ifndef NO_DISPLAY
	ldr	x0, =DECON_F_TRIG
	ldr	w1, =DECON_F_TRIG_HW
	str	w1, [x0]

	/* green band */
	ldr	x0, =FB
	ldr	x2, =(FB_W * BAND_ROWS)
	ldr	w1, =GREEN
1:	str	w1, [x0], #4
	subs	x2, x2, #1
	b.ne	1b

	/* 32 squares: bits 31..0 of our load address */
	adr	x9, _start
	mov	x10, #31			/* bit */
	mov	x11, #0				/* square index */
2:	lsr	x12, x9, x10
	ldr	w13, =GREY
	ldr	w14, =WHITE
	tst	x12, #1
	csel	w13, w14, w13, ne
	/* x15 = FB + ((SQ_Y0 * FB_W) + SQ_X0 + index * SQ_STEP) * 4 */
	mov	x15, #SQ_STEP
	mul	x15, x11, x15
	ldr	x16, =(SQ_Y0 * FB_W + SQ_X0)
	add	x15, x15, x16
	ldr	x16, =FB
	add	x15, x16, x15, lsl #2
	mov	x17, #SQ			/* rows */
3:	mov	x18, #SQ			/* columns */
	mov	x19, x15
4:	str	w13, [x19], #4
	subs	x18, x18, #1
	b.ne	4b
	ldr	x16, =(FB_W * 4)
	add	x15, x15, x16
	subs	x17, x17, #1
	b.ne	3b
	add	x11, x11, #1
	subs	x10, x10, #1
	b.pl	2b
#endif

	/* kernel Image -> PAYLOAD */
	ldr	x0, =PAYLOAD
	adr	x1, kernel
	ldr	x2, kernel_size
	bl	memmove16

	/* device tree -> DTB_ADDR */
	ldr	x0, =DTB_ADDR
	adr	x1, dtb
	ldr	x2, dtb_size
	bl	memmove16

	/*
	 * The boot protocol has the MMU and data cache off, so the copies are
	 * already in RAM; clean anyway in case the data cache was left on, and
	 * drop any stale instructions.
	 */
	ldr	x0, =PAYLOAD
	ldr	x2, kernel_size
	bl	clean_dcache
	ldr	x0, =DTB_ADDR
	ldr	x2, dtb_size
	bl	clean_dcache
	dsb	sy
	ic	iallu
	dsb	sy
	isb

	ldr	x0, =DTB_ADDR
	mov	x1, xzr
	mov	x2, xzr
	mov	x3, xzr
	ldr	x4, =PAYLOAD
	br	x4

/* memmove16(dst x0, src x1, len x2): len a multiple of 16, regions may overlap */
memmove16:
	cmp	x0, x1
	b.eq	9f
	b.hi	5f
6:	ldp	x3, x4, [x1], #16		/* forwards */
	stp	x3, x4, [x0], #16
	subs	x2, x2, #16
	b.hi	6b
	ret
5:	add	x0, x0, x2			/* backwards */
	add	x1, x1, x2
7:	ldp	x3, x4, [x1, #-16]!
	stp	x3, x4, [x0, #-16]!
	subs	x2, x2, #16
	b.hi	7b
9:	ret

/* clean_dcache(addr x0, len x2): clean to the point of coherency, 64-byte lines */
clean_dcache:
	add	x2, x0, x2
	bic	x0, x0, #63
8:	dc	cvac, x0
	add	x0, x0, #64
	cmp	x0, x2
	b.lo	8b
	ret

	.ltorg

	.balign	8
kernel_size:
	.quad	kernel_end - kernel
dtb_size:
	.quad	dtb_end - dtb

	.balign	16
dtb:
	.incbin	DTB_FILE
	.balign	16
dtb_end:

	.balign	16
kernel:
	.incbin	IMAGE_FILE
	.balign	16
kernel_end:
