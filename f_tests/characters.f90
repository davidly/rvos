program characters
  implicit none
  character(32) :: buffer
  character(12) :: result
  character(8) :: parts(3)
  character(3) :: word
  integer :: ios,n
  real :: x
  integer, volatile :: seed
  seed=7
  result=join('SPARC','v8')
  call check(result=='SPARC:v8', 'character function result')
  call edit(result(7:8),'V8')
  call check(result=='SPARC:V8', 'substring argument')
  result(2:7)=result(1:6)
  call check(result=='SSPARC:8', 'overlapping substring')
  parts=['one     ','two     ','three   ']
  call label_parts(parts(3:1:-1))
  call check(all(parts==['3ne     ','2wo     ','1hree   ']), 'character array stride')
  write(buffer,'(i6,1x,f8.3,1x,a)',iostat=ios) seed*123,-2.5,'end'
  call check(ios==0, 'internal formatted write')
  read(buffer,*,iostat=ios) n,x,word
  call check(ios==0, 'internal formatted read')
  call check(n==seed*123.and.x==-2.5.and.word=='end', 'formatted round trip')
  buffer='invalid integer'
  read(buffer,*,iostat=ios) n
  call check(ios>0, 'conversion error iostat')
  print '(a)', 'characters completed with great success'
contains
  subroutine check(ok, label)
    logical, intent(in) :: ok
    character(*), intent(in) :: label
    if (.not. ok) then
      print '(a)', 'FAIL: '//label
      stop 1
    end if
  end subroutine
  subroutine label_parts(values)
    character(*), intent(inout) :: values(:)
    integer :: i
    call check(len(values)==8.and.size(values)==3, 'character descriptor')
    do i=1,size(values)
      write(values(i)(1:1),'(i1)') i
    end do
  end subroutine
  function join(left,right) result(value)
    character(*), intent(in) :: left,right
    character(len(left)+1+len(right)) :: value
    value=left//':'//right
  end function
  subroutine edit(dest,src)
    character(*), intent(out) :: dest
    character(*), intent(in) :: src
    call check(len(dest)==2.and.len(src)==2, 'hidden character lengths')
    dest=src
  end subroutine
end program
