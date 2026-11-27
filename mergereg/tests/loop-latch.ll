@fmt = private constant [10 x i8] c"%d %d %d\0A\00"
declare i32 @printf(ptr, ...)

define i32 @left(i32 %n) {
entry:
  %nonempty = icmp ne i32 %n, 0
  br i1 %nonempty, label %loop, label %exit

loop:
  %i = phi i32 [ 0, %entry ], [ %next, %loop ]
  %sum = phi i32 [ 13, %entry ], [ %updated, %loop ]
  %factor = mul i32 %i, 3
  %updated = add i32 %sum, %factor
  %next = add nuw i32 %i, 1
  %done = icmp eq i32 %next, %n
  br i1 %done, label %exit, label %loop

exit:
  %result = phi i32 [ 13, %entry ], [ %updated, %loop ]
  ret i32 %result
}

define i32 @right(i32 %n) {
entry:
  %nonempty = icmp ne i32 %n, 0
  br i1 %nonempty, label %loop, label %exit

loop:
  %i = phi i32 [ 0, %entry ], [ %next, %loop ]
  %sum = phi i32 [ 29, %entry ], [ %updated, %loop ]
  %previous = phi i32 [ 5, %entry ], [ %factor, %loop ]
  %product = mul i32 %i, %previous
  %factor = xor i32 %product, 17
  %updated = add i32 %sum, %factor
  %next = add nuw i32 %i, 1
  %done = icmp eq i32 %next, %n
  br i1 %done, label %exit, label %loop

exit:
  %result = phi i32 [ 29, %entry ], [ %updated, %loop ]
  ret i32 %result
}

define i32 @predictor(i32 %order, i32 %n) {
entry:
  switch i32 %order, label %empty [
    i32 0, label %odd.preheader
    i32 1, label %even.preheader
  ]

odd.preheader:
  %odd.seed = add i32 %n, 7
  br label %odd.loop

odd.loop:
  %i = phi i32 [ 0, %odd.preheader ], [ %more, %odd.loop ]
  %sum = phi i32 [ %odd.seed, %odd.preheader ], [ %updated, %odd.loop ]
  %factor = mul i32 %i, 3
  %updated = add i32 %sum, %factor
  %more = add nuw i32 %i, 1
  %done = icmp eq i32 %more, %n
  br i1 %done, label %exit, label %odd.loop

even.preheader:
  %even.seed = add i32 %n, 29
  br label %even.loop

even.loop:
  %j = phi i32 [ 0, %even.preheader ], [ %next, %even.loop ]
  %total = phi i32 [ %even.seed, %even.preheader ], [ %increased, %even.loop ]
  %scaled = mul i32 %j, 17
  %increased = add i32 %total, %scaled
  %next = add nuw i32 %j, 1
  %complete = icmp eq i32 %next, %n
  br i1 %complete, label %exit, label %even.loop

empty:
  ret i32 0

exit:
  %result = phi i32 [ %updated, %odd.loop ], [ %increased, %even.loop ]
  ret i32 %result
}

define i32 @main(i32 %argc, ptr %argv) {
entry:
  %n = sub i32 %argc, 1
  %a = call i32 @left(i32 %n)
  %b = call i32 @right(i32 %argc)
  %order = and i32 %argc, 1
  %c = call i32 @predictor(i32 %order, i32 %argc)
  call i32 (ptr, ...) @printf(ptr @fmt, i32 %a, i32 %b, i32 %c)
  ret i32 0
}

; LATCH-LABEL: define internal void @mergereg.shared(
; LATCH: merge.loop:
; LATCH: phi i32
; LATCH: phi i32
; LATCH: phi i32
; LATCH: icmp eq
; LATCH-NEXT: br i1 {{.*}}, label %merge.loop.exit, label %merge.loop

; INPLACE-LABEL: define i32 @predictor(
; INPLACE-NOT: call {{.*}} @mergereg.shared(
; INPLACE: merge.loop.i:
; INPLACE: phi i32
; INPLACE: phi i32
; INPLACE: icmp eq
; INPLACE-NEXT: br i1 {{.*}}, label %{{[^ ]+}}, label %merge.loop.i
