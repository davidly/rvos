program int64bits
  use iso_fortran_env, only: int64
  implicit none
  integer(int64), volatile :: a,b,pattern
  integer(int64) :: q,r,t
  a=30000000123_int64; b=1000000007_int64
  q=a/b; r=mod(a,b)
  call check(q==29_int64.and.r==999999920_int64, 'wide division')
  call check((-a)/b==-29_int64, 'signed division')
  call check(mod(-a,b)==-999999920_int64, 'signed remainder')
  call check(modulo(-a,b)==87_int64, 'modulo sign')
  call check(q*b+r==a, 'wide multiply and add')
  pattern=int(z'123456789ABCDEF0',int64)
  call check(shiftr(pattern,32)==int(z'12345678',int64), 'right shift 32')
  call check(shiftl(pattern,32)==int(z'9ABCDEF000000000',int64), 'left shift 32')
  call check(ishftc(pattern,32)==int(z'9ABCDEF012345678',int64), 'rotate 32')
  call check(ibits(pattern,28,16)==int(z'6789',int64), 'cross word extract')
  t=ibset(0_int64,40)
  call check(btest(t,40).and..not.btest(t,8), 'high bit set')
  call check(ibclr(t,40)==0_int64, 'high bit clear')
  call check(ieor(pattern,not(pattern))==-1_int64, 'bitwise complement')
  call check(popcnt(pattern)==32, 'population count')
  print '(a)', 'int64bits completed with great success'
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
