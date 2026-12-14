; What a thread starts on, and how it's left from anywhere in it.
	section	.text,code
	cnop	0,4
	xdef	vizc_call
	xdef	vizc_unwind
	xdef	vizc_exception
	xdef	vizc_segment
	xdef	vizc_forbid
	xdef	vizc_permit
	xref	rt_exception
	xref	rt_thread_entry
	xref	SysBase

; void vizc_call(void (*fn)(void*), void *arg, void **saved, void *top)
; Calls fn(arg), on a stack of its own if top isn't 0. It returns when fn does, or when vizc_unwind(*saved) is called from
; anywhere below it.
vizc_call:
	movem.l	4(sp),d0-d1/a0-a1	; fn, arg, saved, top
	movem.l	d2-d7/a2-a6,-(sp)
	move.l	a0,a2
	move.l	sp,(a2)
	move.l	a1,d2
	beq.s	.same
	move.l	d2,sp
.same:	move.l	d1,-(sp)
	move.l	d0,a0
	jsr	(a0)
	move.l	(a2),sp
	movem.l	(sp)+,d2-d7/a2-a6
	rts

; void vizc_unwind(void *saved)
vizc_unwind:
	move.l	4(sp),sp
	movem.l	(sp)+,d2-d7/a2-a6
	rts

; exec calls this in a thread that has been sent its exception signal: d0 is the signals, a1 the thread's rt_task. What it
; returns in d0 is the signals to go on listening for.
vizc_exception:
	movem.l	d2-d7/a2-a6,-(sp)
	move.l	d0,d2
	move.l	a1,-(sp)
	jsr	rt_exception
	addq.l	#4,sp
	move.l	d2,d0
	movem.l	(sp)+,d2-d7/a2-a6
	rts

; The "program" CreateProc starts for a thread: a segment as LoadSeg would make it, a size, the next one, then code.
	cnop	0,4
	dc.l	16
vizc_segment:
	dc.l	0
	jmp	rt_thread_entry

; What an atomic operation goes between: no other task runs until the last vizc_permit. They keep every register but a0.
vizc_forbid:
	move.l	SysBase,a0
	addq.b	#1,$127(a0)		; TDNestCnt
	rts
vizc_permit:
	move.l	a6,-(sp)
	move.l	SysBase,a6
	jsr	-138(a6)		; Permit
	move.l	(sp)+,a6
	rts

; A software interrupt's code, for thread_yield: a1 is its data.
	xdef	vizc_yielded
	xref	rt_yielded
vizc_yielded:
	move.l	a1,-(sp)
	jsr	rt_yielded
	addq.l	#4,sp
	rts
