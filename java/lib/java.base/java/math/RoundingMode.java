package java.math;

public enum RoundingMode {
    UP,
    DOWN,
    CEILING,
    FLOOR,
    HALF_UP,
    HALF_DOWN,
    HALF_EVEN,
    UNNECESSARY;

    public static RoundingMode valueOf(int rm) {
        return switch (rm) {
            case BigDecimal.ROUND_UP -> UP;
            case BigDecimal.ROUND_DOWN -> DOWN;
            case BigDecimal.ROUND_CEILING -> CEILING;
            case BigDecimal.ROUND_FLOOR -> FLOOR;
            case BigDecimal.ROUND_HALF_UP -> HALF_UP;
            case BigDecimal.ROUND_HALF_DOWN -> HALF_DOWN;
            case BigDecimal.ROUND_HALF_EVEN -> HALF_EVEN;
            case BigDecimal.ROUND_UNNECESSARY -> UNNECESSARY;
            default -> throw new IllegalArgumentException("argument out of range");
        };
    }
}
