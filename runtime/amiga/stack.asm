; vizc_on_stack(top): calls vizc_run on a stack of its own, and returns when it does or when vizc_leave is called from
; anywhere below it (exitProcess).
	section	.text,code
	cnop	0,4
	xdef	vizc_on_stack
	xdef	vizc_leave
	xref	vizc_run

vizc_on_stack:
	move.l	4(sp),a0
	movem.l	d2-d7/a2-a6,-(sp)
	move.l	sp,saved
	move.l	a0,sp
	jsr	vizc_run
vizc_leave:
	move.l	saved,sp
	movem.l	(sp)+,d2-d7/a2-a6
	rts

	section	.bss,bss
	cnop	0,4
saved:	ds.l	1
