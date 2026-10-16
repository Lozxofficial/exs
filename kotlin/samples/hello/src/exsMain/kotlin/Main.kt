fun main() {
    println("Hello from Kotlin on exs!")
    val xs = (1..10).map { it * it }
    println("squares: $xs, sum ${xs.sum()}")
}
