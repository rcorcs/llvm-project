@fmt = private constant [13 x i8] c"%u %u %u %u\0A\00"

declare i32 @printf(ptr, ...)

; LCS can pair the first add and then open another run for sub/mul.
; Charging for opening a run favors the later add and one contiguous run.
define i32 @shift_a(i32 %x) {
entry:
  %a = add i32 %x, 2
  %s = sub i32 99, %a
  %m = mul i32 %s, 3
  ret i32 %m
}

define i32 @shift_b(i32 %x) {
entry:
  %p = add i32 %x, 7
  %a = add i32 %p, 2
  %s = sub i32 99, %a
  %m = mul i32 %s, 3
  ret i32 %m
}

; One matched multiply uses an earlier shared value on the left and a
; predecessor-local value on the right. The xors use two different earlier
; shared values. A PHI on a predecessor edge cannot use a shared definition.
define i32 @operand_a(i32 %x) {
entry:
  %p = sub i32 %x, 7
  %a = add i32 %p, 11
  %m = mul i32 %a, %x
  %result = xor i32 %m, 51
  ret i32 %result
}

define i32 @operand_b(i32 %x) {
entry:
  %p = udiv i32 %x, 5
  %a = add i32 %p, 11
  %m = mul i32 %p, %x
  %result = xor i32 %a, 51
  %sum = add i32 %result, %m
  ret i32 %sum
}

define i32 @main(i32 %argc, ptr %argv) {
entry:
  %x = add i32 %argc, 31
  %a = call i32 @shift_a(i32 %x)
  %b = call i32 @shift_b(i32 %x)
  %c = call i32 @operand_a(i32 %x)
  %d = call i32 @operand_b(i32 %x)
  call i32 (ptr, ...) @printf(ptr @fmt, i32 %a, i32 %b, i32 %c, i32 %d)
  ret i32 0
}
