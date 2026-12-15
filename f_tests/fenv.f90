program fenv
  use, intrinsic :: ieee_arithmetic
  use, intrinsic :: ieee_exceptions
  implicit none
  logical :: flag
  type(ieee_round_type) :: original, current
  ! RISC-V supports flags and rounding, but has no hardware exception traps.
  call check(.not. ieee_support_halting(ieee_invalid), 'no invalid trap support')
  call check(.not. ieee_support_halting(ieee_divide_by_zero), 'no divide trap support')
  call check(ieee_support_flag(ieee_invalid), 'invalid flag support')
  call ieee_set_flag(ieee_invalid, .true.)
  call ieee_get_flag(ieee_invalid, flag)
  call check(flag, 'set invalid flag')
  call ieee_set_flag(ieee_invalid, .false.)
  call ieee_get_flag(ieee_invalid, flag)
  call check(.not. flag, 'clear invalid flag')
  call ieee_get_rounding_mode(original)
  call check(ieee_support_rounding(ieee_up), 'upward rounding support')
  call ieee_set_rounding_mode(ieee_up)
  call ieee_get_rounding_mode(current)
  call check(current==ieee_up, 'set upward rounding')
  call ieee_set_rounding_mode(original)
  call ieee_get_rounding_mode(current)
  call check(current==original, 'restore rounding mode')
  print '(a)', 'fenv completed with great success'
contains
  subroutine check(ok, label)
    logical, intent(in) :: ok
    character(*), intent(in) :: label
    if (.not. ok) then
      print '(a)', 'FAIL: '//label
      stop 1
    end if
  end subroutine
end program
