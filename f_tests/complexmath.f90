program complexmath
  use iso_fortran_env, only: real32, real64
  implicit none
  integer, volatile :: seed
  complex(real32) :: a,b,c
  complex(real64) :: x,y,z
  real(real64) :: s
  seed=7
  s=real(seed,real64)
  a=cmplx(real(seed,real32),2.0_real32,kind=real32)
  b=cmplx(3.0_real32,-4.0_real32,kind=real32)
  c=a*b
  call check(abs(real(c)-(3*seed+8))<1e-5_real32, 'single product real')
  call check(abs(aimag(c)-(6-4*seed))<1e-5_real32, 'single product imaginary')
  call check(abs(c/b-a)<1e-5_real32, 'single division')
  call check(conjg(a)==cmplx(real(seed,real32),-2.0_real32), 'single conjugate')
  call check(abs(abs(b)-5.0_real32)<1e-5_real32, 'single magnitude')
  x=cmplx(s,2.0_real64,kind=real64)
  y=cmplx(3.0_real64,-4.0_real64,kind=real64)
  z=x*y
  call check(abs(real(z)-(3*s+8))<1e-12_real64, 'double product real')
  call check(abs(aimag(z)-(6-4*s))<1e-12_real64, 'double product imaginary')
  call check(abs(z/y-x)<1e-12_real64, 'double division')
  call check(conjg(x)==cmplx(s,-2.0_real64,kind=real64), 'double conjugate')
  call check(abs(abs(y)-5.0_real64)<1e-12_real64, 'double magnitude')
  z=sqrt(cmplx(-s*s,0.0_real64,kind=real64))
  call check(abs(z-cmplx(0.0_real64,s,kind=real64))<1e-12_real64, 'complex square root')
  print '(a)', 'complexmath completed with great success'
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
