PROGRAM stencil
    IMPLICIT NONE
    INTEGER :: i, acc
    acc = 0
    DO i = 1, 10
        acc = acc + i * 3
    END DO
    PRINT *, acc
END PROGRAM stencil
