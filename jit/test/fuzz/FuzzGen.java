import java.util.*;

/**
 * Random Java programs, one class a seed (jit/test/fuzz.sh). A program is a tree of nodes, each with a
 * plain replacement, so that a failing one is made small by replacing nodes (FuzzRun.reduce): the same
 * seed and the same cuts always give the same source.
 *
 * Expressions and statements come from the tables below. In a template, $X is an expression of type X, `...` the body of a lambda:
 *   I int  J long  F float  D double  Z boolean  c char  s short  b byte  T String
 *   A, B, C classes (C extends B extends A)  N an interface  O Object
 *   arrays: $i int[]  $j long[]  $f float[]  $d double[]  $y byte[]  $h char[]  $k short[]  $z boolean[]
 *   V Object[] (often an A[] or a String[])  W A[] (sometimes a B[])  L an object to lock
 *   $# an index  $=X a variable of type X to assign  $v a new name  $P the program's class  $S statements
 */
public class FuzzGen {
  /** A template: when it applies (a tag, for FUZZ_ONLY and for the places that allow only some), how often. */
  record T(char type, int weight, String tag, String text) {}
  static final List<T> TABLE = new ArrayList<>();
  static void t(char type, int weight, String tag, String... texts) { for (String x : texts) TABLE.add(new T(type, weight, tag, x)); }

  static {
    // "pure": may also be a small callee's (no writes, no calls out).
    t('I', 6, "pure", "($I + $I)", "($I - $I)", "($I * $I)", "($I & $I)", "($I | $I)", "($I ^ $I)", "($I << $I)", "($I >> $I)", "($I >>> $I)", "(-$I)", "(~$I)");
    t('I', 2, "pure", "($I / $I)", "($I % $I)", "($I / s.dz($I))", "($I % s.dz($I))", "(int) $J", "(int) $F", "(int) $D", "(int) $c", "(int) $s", "(int) $b", "(byte) $I", "(short) $I", "(char) $I", "(byte) $J",
      "($Z ? $I : $I)", "($J < $J ? $I : $I)", "Long.compare($J, $J)", "Integer.compare($I, $I)", "Double.compare($D, $D)", "Float.compare($F, $F)", "Integer.signum($I)");
    t('I', 5, "array", "$i[$#]", "$i[$#]", "$y[$#]", "$h[$#]", "$k[$#]", "$i.length", "$V.length", "$j.length", "$i[$I]", "($i[$#] += $I)", "$i[$#]++", "++$y[$#]", "($h[$#] ^= $I)", "$W[$#].x");
    t('I', 5, "field", "$A.x", "$A.getX()", "$B.x", "$A.w", "$A.v", "($A.x += $I)", "$A.x++", "s.vi", "(s.vi = $I)", "$C.x", "$A.n.x", "$N.g0()");
    t('I', 4, "bits", "Integer.bitCount($I)", "Long.bitCount($J)", "Integer.numberOfLeadingZeros($I)", "Integer.numberOfTrailingZeros($I)", "Long.numberOfLeadingZeros($J)", "Long.numberOfTrailingZeros($J)",
      "Integer.reverse($I)", "Integer.reverseBytes($I)", "Integer.rotateLeft($I, $I)", "Integer.rotateRight($I, $I)", "Integer.highestOneBit($I)", "Integer.lowestOneBit($I)", "Integer.compress($I, $I)", "Integer.expand($I, $I)",
      "Short.reverseBytes((short) $I)", "Character.reverseBytes((char) $I)", "Integer.compareUnsigned($I, $I)", "Long.compareUnsigned($J, $J)", "Integer.divideUnsigned($I, $I)", "Integer.remainderUnsigned($I, $I)");
    t('I', 4, "math", "Math.abs($I)", "Math.min($I, $I)", "Math.max($I, $I)", "Math.addExact($I, $I)", "Math.subtractExact($I, $I)", "Math.multiplyExact($I, $I)", "Math.negateExact($I)", "Math.incrementExact($I)", "Math.toIntExact($J)",
      "Math.floorDiv($I, $I)", "Math.floorMod($I, $I)", "Math.round($F)", "Math.clamp($J, -9, 77)", "Float.floatToIntBits($F)", "(Float.floatToRawIntBits($F) >>> 31 & 0)", "Math.getExponent($D)", "Math.getExponent($F)", "Math.absExact($I)", "(int) Float.floatToFloat16($F)");
    t('I', 3, "string", "$T.length()", "$T.charAt($#)", "$T.hashCode()", "$T.indexOf('a')", "$T.compareTo($T)", "Integer.parseInt(\"\" + $b)", "$T.codePointAt(0)", "$T.indexOf($T)");
    t('I', 3, "identity", "(System.identityHashCode($O) == System.identityHashCode(null) ? 1 : 0)", "($A.hashCode() == $A.hashCode() ? 1 : 2)", "Rt.same($O)", "(Thread.currentThread() == s.me ? 1 : 0)", "(Thread.currentThread().isInterrupted() ? 1 : 0)", "$T.hashCode()",
      "Objects.hashCode($T)", "Arrays.hashCode($i)", "Objects.requireNonNull($A).x", "($O.equals($O) ? 1 : 0)", "Arrays.hashCode($y)", "(int) Thread.currentThread().getName().charAt(0) * 0");
    t('I', 4, "atomic", "s.ai.incrementAndGet()", "s.ai.getAndAdd($I)", "s.ai.getAndSet($I)", "(s.ai.compareAndSet($I, $I) ? 1 : 0)", "s.ai.get()", "s.ai.updateAndGet(kq -> kq * 3 + 1)", "(int) VI.getAndAdd(s, $I)", "(int) VI.getVolatile(s)", "(int) VI.getAcquire(s)",
      "(int) VI.compareAndExchange(s, $I, $I)", "(int) VI.getAndBitwiseXor(s, $I)", "(int) VAI.getAndAdd($i, $#, $I)", "(int) VAI.getVolatile($i, $#)", "(VAI.compareAndSet($i, $#, $I, $I) ? 1 : 0)", "s.aia.getAndIncrement($#)", "s.aia.get($#)", "(int) VAI.get($i, $#)", "(int) VI.getOpaque(s)");
    t('I', 4, "unsafe", "U.getInt(s, OI)", "U.getIntVolatile(s, OI)", "U.getAndAddInt(s, OI, $I)", "U.getAndSetInt(s, OI, $I)", "(U.compareAndSetInt(s, OI, $I, $I) ? 1 : 0)", "(U.compareAndSetInt(s, OI, U.getInt(s, OI), $I) ? 1 : 0)", "U.compareAndExchangeInt(s, OI, $I, $I)",
      "U.getInt(s.ua, UI + (($I & 7) << 2))", "U.getByte(s.ua, UI + ($I & 31))", "U.getShort(s.ua, UI + (($I & 15) << 1))", "U.getChar(s.ua, UI + (($I & 15) << 1))", "U.getIntUnaligned(s.ua, UI + ($I & 27))", "(U.getBoolean(s, OZ) ? 1 : 0)", "U.getIntAcquire(s, OI)", "(U.weakCompareAndSetInt(s, OI, -77, $I) ? 1 : 0)");
    t('I', 3, "class", "($O instanceof A ? 1 : 0)", "($O instanceof N0 ? 1 : 0)", "($O instanceof B q ? q.x : -1)", "(A.class.isInstance($O) ? 1 : 0)", "($V instanceof A[] ? 1 : 0)", "(CL[$I & 7].isInstance($O) ? 1 : 0)", "((N0) $O).g0()", "((A) $O).x", "((B) $A).x", "((C) $A).x",
      "($O.getClass() == A.class ? 1 : 0)", "(CL[$I & 7].isAssignableFrom($O.getClass()) ? 1 : 0)", "(CL[$I & 7].isArray() ? 1 : 0)", "((int[]) $O).length", "((Object[]) $O).length", "CL[$I & 7].getModifiers()", "$O.getClass().getName().length() * 0", "(CL[$I & 7].getSuperclass() == Object.class ? 1 : 0)", "(CL[$I & 7].isInterface() ? 1 : 0)");
    t('I', 4, "lambda", "s.fi.applyAsInt($I)", "Rt.ap($v -> `$I`, $I)", "Rt.ap(kq -> kq + s.i0, $I)", "Rt.ap(P::twice, $I)", "Rt.ap2($A::plus, $I)", "Rt.get(() -> `$I`)", "((IntUnaryOperator) (kq -> kq ^ s.i1)).applyAsInt($I)", "s.fi.andThen(kq -> kq + 1).applyAsInt($I)");
    t('I', 2, "handle", "P.mhStat($I)", "P.mhVirt($A, $I)", "P.mhGet($A)");
    t('I', 3, "alloc", "new A($I).x", "new B($I).getX()", "new int[$I & 15].length", "new int[]{$I, $I, $I}[$I & 3]", "new Object[$I & 7].length", "new A[s.ix($I & 7)].length", "new long[$I & 63][$I & 3].length", "new byte[$I % 100].length", "new int[$I & 3][$I & 3][2].length", "$i.clone().length", "new String[$I & 3][].length");
    t('I', 2, "control", "0 + (switch ((int) $I & 7) { case 0 -> $I; case 1, 5 -> $I; case 3 -> { $S yield $I; } default -> $I; })", "0 + (switch ($T) { case \"a\" -> 1; case \"ab\" -> $I; default -> $I; })", "0 + (switch ($O) { case null -> 0; case String q -> q.length(); case B q when q.x > 3 -> $I; case A q -> q.x; default -> 9; })");

    t('J', 6, "pure", "($J + $J)", "($J - $J)", "($J * $J)", "($J & $J)", "($J | $J)", "($J ^ $J)", "($J << $I)", "($J >> $I)", "($J >>> $I)", "(-$J)", "(long) $I", "($I & 0xffffffffL)");
    t('J', 2, "pure", "($J / $J)", "($J % $J)", "(long) $D", "(long) $F", "($Z ? $J : $J)", "($J / s.dz($I))", "($J << $J)");
    t('J', 3, "array", "$j[$#]", "($j[$#] -= $J)", "$j[$#]++");
    t('J', 3, "field", "$A.y", "$A.getY()", "($A.y = $J)", "s.vl", "(s.vl = $J)");
    t('J', 3, "math", "Math.abs($J)", "Math.min($J, $J)", "Math.max($J, $J)", "Math.multiplyHigh($J, $J)", "Math.unsignedMultiplyHigh($J, $J)", "Math.addExact($J, $J)", "Math.multiplyExact($J, $J)", "Math.multiplyFull($I, $I)", "Math.floorMod($J, $J)", "Math.floorDiv($J, $J)", "Math.round($D)", "Double.doubleToLongBits($D)");
    t('J', 2, "bits", "Long.reverse($J)", "Long.reverseBytes($J)", "Long.rotateLeft($J, $I)", "Long.rotateRight($J, $I)", "Long.highestOneBit($J)", "Long.divideUnsigned($J, $J)", "Long.remainderUnsigned($J, $J)", "Long.compress($J, $J)", "Long.expand($J, $J)", "Integer.toUnsignedLong($I)");
    t('J', 3, "atomic", "s.al.addAndGet($J)", "s.al.getAndSet($J)", "(s.al.compareAndSet($J, $J) ? 1L : 0L)", "s.al.incrementAndGet()", "(long) VJ.getAndAdd(s, $J)", "(long) VJ.compareAndExchange(s, $J, $J)", "(long) VJ.getVolatile(s)", "(long) VAJ.getAndAdd($j, $#, $J)");
    t('J', 3, "unsafe", "U.getLong(s, OJ)", "U.getAndAddLong(s, OJ, $J)", "(U.compareAndSetLong(s, OJ, $J, $J) ? 1L : 0L)", "(U.compareAndSetLong(s, OJ, U.getLongVolatile(s, OJ), $J) ? 1L : 0L)", "U.getLong(s.ua, UI + (($I & 3) << 3))", "U.getLongUnaligned(s.ua, UI + ($I & 23))", "U.compareAndExchangeLong(s, OJ, $J, $J)", "U.getAndSetLong(s, OJ, $J)", "U.getLongVolatile(s, OJ)");

    t('D', 5, "pure", "($D + $D)", "($D - $D)", "($D * $D)", "($D / $D)", "($D % $D)", "(double) $I", "(double) $J", "(double) $F", "(-$D)", "($Z ? $D : $D)");
    t('D', 3, "math", "Math.sqrt($D)", "Math.abs($D)", "Math.floor($D)", "Math.ceil($D)", "Math.rint($D)", "Math.min($D, $D)", "Math.max($D, $D)", "Math.fma($D, $D, $D)", "Math.copySign($D, $D)", "Math.signum($D)", "Math.sin($D)", "Math.cos($D)", "Math.tan($D)", "Math.exp($D)", "Math.log($D)", "Math.log10($D)", "Math.pow($D, $D)",
      "Math.atan2($D, $D)", "Math.hypot($D, $D)", "Math.cbrt($D)", "Math.ulp($D)", "Math.nextUp($D)", "Math.scalb($D, $I)", "Math.sinh($D)", "Math.tanh($D)", "StrictMath.sin($D)", "Double.longBitsToDouble($J)");
    t('D', 3, "array", "$d[$#]", "($d[$#] = $D)", "($d[$#] += $D)");
    t('D', 3, "field", "$A.e", "$A.getE()", "($A.e = $D)");
    t('D', 1, "unsafe", "U.getDouble(s, OD)", "U.getDoubleVolatile(s, OD)");
    t('F', 5, "pure", "($F + $F)", "($F - $F)", "($F * $F)", "($F / $F)", "($F % $F)", "(float) $I", "(float) $J", "(float) $D", "(-$F)");
    t('F', 2, "math", "Math.abs($F)", "Math.min($F, $F)", "Math.max($F, $F)", "Math.fma($F, $F, $F)", "Float.intBitsToFloat($I)", "Math.signum($F)", "Float.float16ToFloat((short) $I)", "Math.scalb($F, $I)");
    t('F', 3, "array", "$f[$#]", "($f[$#] = $F)");

    t('Z', 6, "pure", "($I < $I)", "($I >= $I)", "($I == $I)", "($I != $I)", "($J > $J)", "($J == $J)", "($D < $D)", "($D >= $D)", "($F <= $F)", "($F != $F)", "($D == $D)", "($Z && $Z)", "($Z || $Z)", "(!$Z)", "($Z ^ $Z)", "($I > 0)", "(($I & 1) == 0)", "($O == null)", "($O != $O)", "($c < 'm')");
    t('Z', 2, "array", "$z[$#]", "($z[$#] = $Z)", "($z[$#] ^= $Z)");
    t('Z', 2, "field", "$A.q", "$A.isQ()", "($A.q = $Z)");
    t('Z', 2, "class", "($O instanceof A)", "($O instanceof String)", "($O instanceof int[])", "($O instanceof Object[])", "($O instanceof N0[])", "($O instanceof Cloneable)", "$T.equals($O)", "Double.isNaN($D)", "Double.isInfinite($D)", "Float.isNaN($F)", "($O instanceof Comparable<?>)");
    t('Z', 2, "atomic", "s.ar.compareAndSet($O, $O)", "s.ar.compareAndSet(s.ar.get(), $O)", "VO.compareAndSet(s, $O, $O)", "VO.compareAndSet(s, (Object) s.vo, $O)", "VAO.compareAndSet($V, $#, $O, $O)", "s.ab.getAndSet($Z)");
    t('Z', 2, "unsafe", "U.compareAndSetReference(s, OO, $O, $O)", "U.compareAndSetReference(s, OO, U.getReference(s, OO), $O)");
    t('c', 1, "pure", "(char) $I", "(char) ($I & 127)"); t('c', 1, "array", "$h[$#]"); t('c', 1, "string", "$T.charAt($#)", "Character.toUpperCase((char) ($I & 127))");
    t('s', 1, "pure", "(short) $I"); t('s', 1, "array", "$k[$#]"); t('b', 1, "pure", "(byte) $I"); t('b', 1, "array", "$y[$#]");
    t('T', 3, "string", "Rt.cut($T + $I)", "Rt.cut($T + $T)", "Rt.cut(\"<\" + $J + $c + $Z + $D + \">\")", "$T.substring($I & 1)", "Rt.cut(new StringBuilder().append($T).append($I).append($c).toString())", "Integer.toString($I)", "String.valueOf($c)", "Integer.toHexString($I)", "$T.replace('a', 'b')", "Rt.cut($T.concat($T))",
      "Long.toString($J)", "$T.trim()", "String.valueOf($T)", "Rt.cut(String.valueOf($h))", "$T.toUpperCase(Locale.ROOT)", "Rt.cut($T.repeat($I & 3))");
    t('T', 2, "pure", "($Z ? $T : $T)"); t('T', 2, "class", "(String) $O", "$O.getClass().getSimpleName()"); t('T', 2, "field", "$A.t", "$A.getT()", "($A.t = $T)"); t('T', 1, "array", "(String) (Object) $V[$#]");

    t('A', 4, "alloc", "new A($I)", "new B($I)", "new C($I)"); t('A', 3, "field", "$A.n", "$A.getN()", "($A.n = $A)", "$A.self()", "$B.n"); t('A', 2, "class", "(A) $O", "(A) $N", "A.class.cast($O)"); t('A', 2, "array", "$W[$#]", "($W[$#] = $A)", "(A) $V[$#]"); t('A', 2, "pure", "($Z ? $A : $A)", "$B", "$C");
    t('B', 3, "alloc", "new B($I)", "new C($I)"); t('B', 2, "class", "(B) $A", "(B) $O"); t('B', 1, "pure", "($Z ? $B : $B)");
    t('C', 3, "alloc", "new C($I)"); t('C', 1, "class", "(C) $A", "(C) $O");
    t('N', 3, "alloc", "new A($I)", "new D0($I)", "new C($I)"); t('N', 2, "class", "(N0) $O", "(N0) $V[$#]"); t('N', 2, "pure", "$A", "($Z ? $N : $N)"); t('N', 2, "lambda", "P.nl($I)");
    t('O', 3, "pure", "$A", "$N", "$T", "$i", "$V", "($Z ? $O : $O)", "null"); t('O', 2, "alloc", "new Object()", "new int[$I & 7]", "new A[$I & 3]", "Integer.valueOf($I)", "Long.valueOf($J)", "new Object[]{$O, $O}", "Double.valueOf($D)"); t('O', 2, "array", "$V[$#]", "($V[$#] = $O)", "(Object) $W[$#]", "$i.clone()", "$V.clone()"); t('O', 2, "field", "$A.r", "($A.r = $O)", "s.vo", "(s.vo = $O)");
    t('O', 2, "atomic", "s.ar.get()", "s.ar.getAndSet($O)", "(Object) VO.getAndSet(s, $O)", "(Object) VO.getAcquire(s)", "(Object) VAO.getAndSet($V, $#, $O)", "(Object) VO.compareAndExchange(s, $O, $O)", "(Object) VAO.getVolatile($V, $#)");
    t('O', 2, "unsafe", "U.getReference(s, OO)", "U.getReferenceVolatile(s, OO)", "U.getAndSetReference(s, OO, $O)", "U.compareAndExchangeReference(s, OO, $O, $O)", "U.getReference(s.ob, UV + (long) ($I & 3) * US)");
    t('O', 1, "class", "(Object) $O.getClass()", "CL[$I & 7]");
    t('i', 2, "alloc", "new int[8]", "new int[]{$I, $I, 3, 4, 5, 6, 7, 8}", "new int[s.ix($I & 15)]", "$i.clone()", "new int[$I & 31]"); t('i', 1, "class", "(int[]) $O"); t('i', 1, "pure", "($Z ? $i : $i)"); t('i', 1, "copy", "Arrays.copyOf($i, 8)", "Arrays.copyOfRange($i, $I & 3, 9)");
    t('j', 2, "alloc", "new long[8]", "new long[]{$J, $J, 3, $J, 5, 6, 7, 8}"); t('d', 2, "alloc", "new double[]{$D, 1, 2, 3, 4, 5, 6, $D}", "new double[8]"); t('f', 2, "alloc", "new float[]{$F, 1, 2, 3, 4, 5, 6, $F}"); t('y', 2, "alloc", "new byte[8 + ($I & 15)]", "new byte[]{1, $b, 3, 4, 5, 6, 7, $b}");
    t('y', 1, "copy", "Arrays.copyOf($y, 12)"); t('h', 2, "alloc", "new char[8]", "$T.toCharArray()", "new char[]{'a', $c, 'c', 'd', $c, 'f', 'g', 'h'}"); t('k', 2, "alloc", "new short[]{1, $s, 3, 4, 5, 6, 7, $s}"); t('z', 2, "alloc", "new boolean[8]", "new boolean[]{$Z, true, false, $Z, true, false, true, $Z}");
    t('V', 3, "alloc", "new Object[]{$O, $O, $A, $T, null, $O, $O, $O}", "new A[8]", "new String[]{\"a\", $T, $T, null, \"e\", \"f\", \"g\", \"h\"}", "new Object[8]", "new N0[]{$N, $N, $A, null, $A, $B, $N, $N}"); t('V', 2, "pure", "$W"); t('V', 1, "class", "(Object[]) $O"); t('V', 1, "copy", "Arrays.copyOf($V, 8)", "$W.clone()");
    t('W', 3, "alloc", "new A[]{$A, $A, $B, null, $A, $C, $A, $A}", "new B[]{$B, $B, $C, null, $B, $B, $B, $B}", "new A[8]", "new C[8]"); t('W', 1, "class", "(A[]) $V");
    t('L', 5, "pure", "s.lk", "s.lk2", "$A", "$i", "$j", "s.gate", "s", "$V");  // never $O: a literal or a class is shared, and two threads would take such locks in any order

    // Statements ('S').
    t('S', 8, "pure", "$=I = $I;", "$=J = $J;", "$=D = $D;", "$=T = $T;", "$=A = $A;", "$=O = $O;", "$=Z = $Z;", "$=F = $F;");
    t('S', 3, "pure", "$=I += $I;", "$=I ^= $J;", "$=J += $I;", "$=J *= $J;", "$=D += $D;", "$=I <<= $I;", "$=J >>>= $I;", "$=c += $I;", "$=b *= $I;", "$=s -= $I;", "$=I++;", "$=J--;", "$=B = $B;", "$=C = $C;", "$=N = $N;", "$=c = $c;", "$=b = $b;", "$=s = $s;", "$=f = $f;", "$=y = $y;", "$=h = $h;", "$=k = $k;", "$=z = $z;", "$=d = $d;", "$=j = $j;");
    t('S', 4, "pure", "$=i = $i;", "$=V = $V;", "$=W = $W;", "s.t($I);", "s.t($J);", "s.t($O);", "s.tick();", "s.tick();", "s.tick();");
    t('S', 5, "array", "$i[$#] = $I;", "$j[$#] = $J;", "$d[$#] = $D;", "$y[$#] = $b;", "$h[$#] = $c;", "$k[$#] = $s;", "$z[$#] = $Z;", "$f[$#] = $F;", "$V[$#] = $O;", "$V[$#] = $T;", "$W[$#] = $A;", "$V[$#] = $A;");
    t('S', 4, "field", "$A.x = $I;", "$A.y += $J;", "$A.r = $O;", "$A.n = $A;", "$A.q = $Z;", "$A.w = $b;", "$A.v++;", "$A.setR($O);", "$A.setX($I);", "$A.t = $T;", "$A.e = $D;", "s.vo = $O;");
    t('S', 5, "copy", "System.arraycopy($i, $I & 3, $i, $I & 3, $I & 7);", "System.arraycopy($i, $I & 3, $i, $I & 3, 5);", "System.arraycopy($V, $I & 3, $V, $I & 3, $I & 7);", "System.arraycopy($W, $I & 3, $V, $I & 3, $I & 5);", "System.arraycopy($V, 0, $W, $I & 3, $I & 5);", "System.arraycopy($y, $I & 3, $y, $I & 3, $I & 7);", "System.arraycopy($O, 0, $O, 0, $I & 3);",
      "System.arraycopy($i, s.ix(0), $i, 0, 8);", "System.arraycopy($j, $I & 3, $j, $I & 3, s.ix(4));", "System.arraycopy($h, $I & 1, $h, $I & 3, 5);", "{ int[] $v = $i; System.arraycopy($v, 0, $v, 1, $v.length - 1); s.t($v); }", "{ Object[] $v = $V; System.arraycopy($v, 1, $v, 0, $v.length - 1); s.t($v); }", "{ byte[] $v = $y; System.arraycopy($v, 0, $v, 3, $v.length - 3); }", "System.arraycopy($i, 0, $j, 0, $I & 3);", "Arrays.fill($i, $I);", "Arrays.fill($V, $O);",
      "System.arraycopy($d, $I & 3, $d, 1, 4);", "System.arraycopy($k, 0, $k, $I & 3, 4);", "System.arraycopy($z, $I & 3, $z, 0, 5);", "System.arraycopy($f, $I & 3, $f, 0, 5);", "System.arraycopy($V, $I, $V, $I, $I);");
    t('S', 4, "atomic", "s.ar.set($O);", "s.ai.lazySet($I);", "VI.setVolatile(s, $I);", "VI.setRelease(s, $I);", "VO.setVolatile(s, $O);", "VAO.setVolatile($V, $#, $O);", "VAI.setRelease($i, $#, $I);", "P.SHI.addAndGet($I);", "P.SHJ.getAndAdd($J);", "{ int $v, $wv = $I; do { $v = P.SHI.get(); } while (!P.SHI.compareAndSet($v, $v + $wv)); }", "VSH.getAndAdd($J);", "VarHandle.fullFence();", "P.SHI.incrementAndGet();", "{ long $v, $wv = $J; do { $v = P.SHJ.get(); } while (!P.SHJ.weakCompareAndSetPlain($v, $v ^ $wv)); }".replace("^", "+"));
    t('S', 3, "unsafe", "U.putInt(s, OI, $I);", "U.putIntVolatile(s, OI, $I);", "U.putReference(s, OO, $O);", "U.putReferenceVolatile(s, OO, $O);", "U.putReferenceRelease(s, OO, $O);", "U.putLong(s, OJ, $J);", "U.putDouble(s, OD, $D);", "U.putBoolean(s, OZ, $Z);", "U.putByte(s.ua, UI + ($I & 31), $b);", "U.putShort(s.ua, UI + (($I & 15) << 1), $s);", "U.putChar(s.ua, UI + (($I & 15) << 1), $c);", "U.putLongUnaligned(s.ua, UI + ($I & 23), $J);", "U.putIntRelease(s.ua, UI + (($I & 7) << 2), $I);", "U.putReference(s.ob, UV + (long) ($I & 3) * US, $O);");
    t('S', 6, "control", "if ($Z) { $S }", "if ($Z) { $S } else { $S }", "for (int $n = 0; $n < $%; $n++) { $S }", "for (int $n = $%; $n > 0; $n -= 2) { $S }", "{ int $n = 0; while ($n < $%) { $n++; $S if ($Z) continue; $S } }", "{ int $n = 0; do { $S if ($Z) break; $S } while (++$n < $%); }");
    t('S', 3, "control", "switch ((int) $I & 7) { case 0: $S case 1: $S break; case 4: $S break; default: $S }", "switch ((int) $I) { case -100: $S break; case 0: case 1: $S break; case 100000: $S break; default: }", "$n: for (int $m = 0; $m < 4; $m++) { for (int $v = 0; $v < 5; $v++) { $S if ($Z) continue $n; if ($Z) break $n; } }",
      "for (int $v : $i) { s.t($v); $S if ($Z) break; }", "for (Object $v : $V) { if ($v instanceof A) { $S } }", "for (int $n = 0; $n < 300; $n++) { $=I += $n ^ $I; $=J ^= $J; }", "if ($Z) return $R;", "switch ($T) { case \"a\": $S break; case \"q\": $S default: $S }");
    t('S', 5, "except", "try { $S } catch (RuntimeException $v) { s.ex($v); $S }", "try { $S } finally { $S }", "try { $S $S } catch (Throwable $v) { s.ex($v); } finally { $S }", "try { $S } catch (NullPointerException | ArithmeticException $v) { s.ex($v); $S } catch (IndexOutOfBoundsException $v) { s.t($I); }", "try { $S } catch (Rt.Bad $v) { $S throw new IllegalStateException(\"w\", $v); }",
      "try { $S } catch (ClassCastException | ArrayStoreException | NegativeArraySizeException $v) { s.ex($v); $S }", "try { $S } finally { if ($Z) return $R; }", "if ($Z) throw new UnsupportedOperationException($T);", "try { try { $S } finally { $S } } catch (Exception $v) { s.ex($v); }", "try (Rt.Res $v = new Rt.Res(s, $I)) { $S }",
      "for (int $n = 0; $n < 3; $n++) { try { $S if ($Z) continue; $S } catch (RuntimeException $v) { s.ex($v); if ($Z) break; } finally { s.t($n); $S } }");
    t('S', 5, "lock", "synchronized ($L) { $S }", "synchronized ($L) { $S }", "synchronized (s.lk) { synchronized (s.lk) { $S } $S }", "synchronized (s.lk) { $S synchronized (s.lk2) { $S } }", "for (int $n = 0; $n < 4; $n++) { synchronized (s.lk) { $S if ($Z) break; if ($Z) continue; $S } }", "synchronized ($L) { $S if ($Z) return $R; }", "try { synchronized (s.lk2) { $S throw new RuntimeException($T); } } catch (RuntimeException $v) { s.ex($v); }",
      "{ Object $v = $L; synchronized ($v) { s.t($v.hashCode() == System.identityHashCode($v) ? 1 : 2); $S } }", "{ Object $v = new Object(); int $u = $v.hashCode(); synchronized ($v) { $S s.t($u == $v.hashCode() ? 1 : 0); } }", "{ Object $v = new Object(); synchronized ($v) { int $u = $v.hashCode(); $S s.t($u == $v.hashCode() ? 1 : 0); } }", "synchronized (s.lk) { s.lk.notifyAll(); $S }", "s.lk.notify();", "synchronized (P.class) { long $v = sh; $S sh = $v + $I; }", "synchronized (P.class) { sh += $J; }",
      "s.t(Thread.holdsLock(s.lk) ? 1 : 0);", "synchronized (s.lk) { try { $S } finally { synchronized (s.lk) { $S } } }", "synchronized (new Object()) { $S }", "synchronized (s.lk) { synchronized (s.lk) { synchronized (s.lk) { synchronized (s.lk) { s.t(4); $S } } } }", "synchronized (s.lk2) { s.gc(); $S }");
    t('S', 1, "lock", "synchronized (s.lk) { try { s.lk.wait(1); } catch (InterruptedException $v) {} $S }", "synchronized ($L) { synchronized (s.lk2) { try { s.lk2.wait(1); } catch (InterruptedException $v) {} } $S }", "synchronized (s.lk) { synchronized (s.lk) { try { s.lk.wait(0, 1); } catch (InterruptedException $v) {} $S } $S }");
    t('S', 3, "alloc", "s.gc();", "s.churn(900);", "s.churn(3000);", "$=O = new Object[]{$A, $T, $i, $O};", "try { s.t(new int[Integer.MAX_VALUE].length); } catch (OutOfMemoryError $v) { s.t(5); }", "{ A $v = null; for (int $n = 0; $n < 40; $n++) { A $m = new A($n); $m.n = $v; $v = ($n & 7) == 0 ? null : $m; } $=A = $v; }", "for (int $n = 0; $n < 60; $n++) { $=O = new long[$n]; $S }", "s.t(new long[$I & 7][s.ix($I & 3)]);", "s.t(new int[$I]);".replace("$I", "$I | 0x80000000"), "s.t(new A[$I & 3][$I & 3]);", "{ int[][] $v = new int[4][8]; $v[$I & 3][$#] = $I; s.t($v[$I & 3]); }");
    t('S', 2, "lambda", "Rt.run(() -> `{ $S }`);", "Rt.run(s::tick);", "$=I = Rt.ap($v -> `{ $S return $I; }`, $I);", "{ int $v = $I; $=I = Rt.ap(kq -> kq * $v, $I); }", "s.fi = kq -> kq + 7;", "{ A $v = $A; s.fi = $v::plus; }", "s.fi = P::twice;");
  }

  // ---- the tree

  static final class Node {
    final int id; final String alt; final List<Object> parts = new ArrayList<>();
    Node(int id, String alt) { this.id = id; this.alt = alt; }
    void emit(StringBuilder b, BitSet cut) {
      if (cut.get(id)) { b.append(alt); return; }
      for (Object o : parts) if (o instanceof Node n) n.emit(b, cut); else b.append(o);
    }
  }
  static final class Var { final char type; final String name; final boolean assign, capture; Var(char t, String n, boolean a, boolean c) { type = t; name = n; assign = a; capture = c; } }
  static final class M {
    String name; char ret; char[] params; int kind; boolean sync, rounds; String in;
    static final int STATIC = 0, VIRTUAL = 1, INTERFACE = 2, SMALL = 3, RECURSIVE = 4, LONG = 5, PRIVATE = 6;
  }
  static final class Ctx {
    final List<Var> vars = new ArrayList<>(); boolean lambda, small, closed; /* closed: no return from here */ char ret; int limit; M self; int size;
    Ctx child() { Ctx c = new Ctx(); c.vars.addAll(vars); c.lambda = lambda; c.closed = closed; c.small = small; c.ret = ret; c.limit = limit; c.self = self; return c; }
  }

  final int seed; final SplittableRandom r; final boolean mt; final String P; final Set<String> focus;
  int ids = 0, names = 0;
  final List<M> methods = new ArrayList<>();
  final List<Object> out = new ArrayList<>();

  FuzzGen(int seed, Set<String> focus) {
    this.seed = seed; this.focus = focus; r = new SplittableRandom(new Random(seed * 1000003L).nextLong())  /* close seeds: unlike programs */; mt = (seed & 1) == 1; P = "F" + seed;
    program();
  }
  int nodes() { return ids; }
  String source(BitSet cut) {
    StringBuilder b = new StringBuilder();
    for (Object o : out) if (o instanceof Node n) n.emit(b, cut); else b.append(o);
    return b.toString();
  }
  /** The nodes that are in the source, the outermost first in their place. */
  List<Integer> emitted(BitSet cut) { List<Integer> l = new ArrayList<>(); for (Object o : out) if (o instanceof Node n) walk(n, cut, l); return l; }
  static void walk(Node n, BitSet cut, List<Integer> l) { if (cut.get(n.id)) return; l.add(n.id); for (Object o : n.parts) if (o instanceof Node k) walk(k, cut, l); }
  boolean p(int percent) { return r.nextInt(100) < percent; }
  String pick(String... x) { return x[r.nextInt(x.length)]; }

  static String type(char c) {
    return switch (c) { case 'I' -> "int"; case 'J' -> "long"; case 'F' -> "float"; case 'D' -> "double"; case 'Z' -> "boolean"; case 'c' -> "char"; case 's' -> "short"; case 'b' -> "byte"; case 'T' -> "String"; case 'A' -> "A"; case 'B' -> "B"; case 'C' -> "C"; case 'N' -> "N0"; case 'O', 'L' -> "Object";
      case 'i' -> "int[]"; case 'j' -> "long[]"; case 'f' -> "float[]"; case 'd' -> "double[]"; case 'y' -> "byte[]"; case 'h' -> "char[]"; case 'k' -> "short[]"; case 'z' -> "boolean[]"; case 'V' -> "Object[]"; case 'W' -> "A[]"; default -> throw new IllegalArgumentException("" + c); };
  }
  static boolean primitive(char c) { return "IJFDZcsb".indexOf(c) >= 0; }
  static String plain(char c) {
    return switch (c) { case 'I' -> "1"; case 'J' -> "1L"; case 'F' -> "1f"; case 'D' -> "1d"; case 'Z' -> "s.z0"; case 'c' -> "'c'"; case 's' -> "(short) 1"; case 'b' -> "(byte) 1"; case 'T' -> "\"p\""; case 'O' -> "s.o0"; case 'L' -> "s.lk"; case 'A' -> "s.a0"; case 'B' -> "s.b1"; case 'C' -> "s.c1"; case 'N' -> "s.n0";
      case 'i' -> "s.ia"; case 'j' -> "s.la"; case 'f' -> "s.fa"; case 'd' -> "s.da"; case 'y' -> "s.ya"; case 'h' -> "s.ca"; case 'k' -> "s.ka"; case 'z' -> "s.za"; case 'V' -> "s.oa"; case 'W' -> "s.aa"; default -> "null"; };
  }
  static final Map<Character, String[]> FIELDS = Map.ofEntries(Map.entry('I', new String[]{"i0", "i1", "i2"}), Map.entry('J', new String[]{"l0", "l1"}), Map.entry('F', new String[]{"f0"}), Map.entry('D', new String[]{"d0", "d1"}), Map.entry('Z', new String[]{"z0"}), Map.entry('c', new String[]{"c0"}), Map.entry('s', new String[]{"h0"}), Map.entry('b', new String[]{"y0"}),
    Map.entry('T', new String[]{"t0", "t1"}), Map.entry('O', new String[]{"o0", "o1"}), Map.entry('A', new String[]{"a0", "a1"}), Map.entry('B', new String[]{"b1"}), Map.entry('C', new String[]{"c1"}), Map.entry('N', new String[]{"n0", "n1"}), Map.entry('i', new String[]{"ia", "ib"}), Map.entry('j', new String[]{"la"}), Map.entry('f', new String[]{"fa"}), Map.entry('d', new String[]{"da"}), Map.entry('y', new String[]{"ya"}),
    Map.entry('h', new String[]{"ca"}), Map.entry('k', new String[]{"ka"}), Map.entry('z', new String[]{"za"}), Map.entry('V', new String[]{"oa"}), Map.entry('W', new String[]{"aa"}));

  String literal(char t) {
    return switch (t) {
      case 'I' -> pick("0", "1", "(-1)", "2", "3", "7", "31", "32", "33", "100", "255", "256", "(-128)", "65535", "65536", "Integer.MAX_VALUE", "Integer.MIN_VALUE", "" + r.nextInt(1000), "0x" + Integer.toHexString(r.nextInt()), "-5", "4").replaceAll("^(-.*)$", "($1)");
      case 'J' -> pick("0L", "1L", "(-1L)", "Long.MAX_VALUE", "Long.MIN_VALUE", "63L", "64L", "0xffffffffL", "0x80000000L", "0x" + Long.toHexString(r.nextLong()) + "L", r.nextInt(1000) + "L");
      case 'F' -> pick("0f", "(-0f)", "1.5f", "Float.NaN", "Float.MAX_VALUE", "Float.MIN_VALUE", "Float.POSITIVE_INFINITY", "3e9f", "0.1f", "(-2.5f)", "16777217f");
      case 'D' -> pick("0d", "(-0d)", "1.5d", "Double.NaN", "Double.MAX_VALUE", "Double.MIN_VALUE", "Double.NEGATIVE_INFINITY", "3e9d", "0.1d", "(-2.5d)", "1e19d", "0.5d", "100.25d");
      case 'Z' -> pick("true", "false");
      case 'c' -> pick("'a'", "'z'", "'\\u00e9'", "'\\uffff'", "'0'"); case 's' -> pick("(short) -1", "(short) 300", "Short.MIN_VALUE"); case 'b' -> pick("(byte) -1", "(byte) 77", "Byte.MIN_VALUE");
      case 'T' -> pick("\"\"", "\"a\"", "\"ab\"", "\"q\"", "\"h\\u00e9l\\u4e2do\"", "\"12\"", "\"b a \"");
      default -> null;
    };
  }

  // ---- expressions

  Node node(String alt) { return new Node(ids++, alt); }
  boolean allowed(T t, Ctx c) {
    if (c.small) return t.tag.equals("pure") && !t.text.contains("s.") && !t.text.contains("$=") || t.tag.equals("array") && !t.text.contains("=") && !t.text.contains("++") || t.tag.equals("field") && !t.text.contains("=") && !t.text.contains("++") && !t.text.contains("s.") || t.tag.equals("bits");
    if ((c.lambda || c.closed) && (t.text.contains("return $R") || t.text.contains("$S") && t.type != 'S')) return false;
    return true;
  }
  static final int CAP = 170;
  Object expr(char t, int depth, Ctx c) {
    c.size++;
    if (depth <= 0 || p(22) || c.size > CAP) return leaf(t, c);
    // calls to the program's own methods
    if (!c.small && p(16)) { Object call = call(t, depth, c); if (call != null) return call; }
    T best = choose(t, c);
    if (best == null) return leaf(t, c);
    Node n = node(cast(t, plain(t)));
    if (primitive(t)) { n.parts.add(best.text.contains(" ? ") ? "((" + type(t) + ") " : "("); fill(n, best.text.contains(" ? ") && !best.text.startsWith("(") ? "(" + best.text + ")" : best.text, depth, c); n.parts.add(")"); }
    else if (!best.text.contains("$") || p(6)) { if (c.small || "L".indexOf(t) >= 0) { n.parts.add("("); fill(n, best.text, depth, c); n.parts.add(")"); } else { n.parts.add("((" + type(t) + ") s.nz("); fill(n, best.text, depth, c); n.parts.add("))"); } }
    else { n.parts.add("((" + type(t) + ") "); n.parts.add(best.text.startsWith("(") ? "(" : "("); fill(n, best.text, depth, c); n.parts.add("))"); }
    return n;
  }
  static String cast(char t, String x) { return x.startsWith("(") ? "(" + x + ")" : x; }
  T choose(char t, Ctx c) {
    int total = 0;
    for (T x : TABLE) if (x.type == t && allowed(x, c)) total += weight(x);
    if (total == 0) return null;
    int k = r.nextInt(total);
    for (T x : TABLE) if (x.type == t && allowed(x, c) && (k -= weight(x)) < 0) return x;
    return null;
  }
  int weight(T x) { return focus.contains(x.tag) ? x.weight * 6 : x.weight; }

  String leaf(char t, Ctx c) {
    if (t == 'L') return pick("s.lk", "s.lk2", "s.lk", "s.gate");
    if (!primitive(t) && !c.small && p(4)) return "((" + type(t) + ") s.nz(" + leaf(t, c) + "))";
    List<String> l = new ArrayList<>();
    for (Var v : c.vars) if (v.type == t) { l.add(v.name); l.add(v.name); }
    String[] f = FIELDS.get(t);
    if (f != null) for (String x : f) { l.add("s." + x); if (!mt && !c.small && p(30)) l.add("g" + x); }
    if (l.isEmpty() || p(primitive(t) || t == 'T' ? 35 : 0)) { String x = literal(t); if (x != null) return cast(t, x); }
    return l.get(r.nextInt(l.size()));
  }
  String lvalue(char t, Ctx c) {
    List<String> l = new ArrayList<>();
    if (!c.lambda) for (Var v : c.vars) if (v.type == t && v.assign) { l.add(v.name); l.add(v.name); l.add(v.name); }
    for (String x : FIELDS.get(t)) { l.add("s." + x); if (!mt) l.add("g" + x); }
    return l.get(r.nextInt(l.size()));
  }

  /** Fills a template's holes; what it declares ($n, $m: ints) is seen by its statements. */
  void fill(Node n, String text, int depth, Ctx outer) {
    Ctx c = outer; Map<Character, String> named = new HashMap<>();
    StringBuilder b = new StringBuilder();
    for (int i = 0; i < text.length(); i++) {
      char x = text.charAt(i);
      if (x == '`') {  // the body of a lambda, which may capture little; and back
        if (c != outer) { outer.size = c.size; c = outer; continue; }
        c = outer.child(); c.lambda = true; c.vars.removeIf(v -> !v.capture); c.size = outer.size;
        if (named.containsKey('v')) c.vars.add(new Var('I', named.get('v'), false, true));
        continue;
      }
      if (x != '$') { b.append(x); continue; }
      char h = text.charAt(++i);
      if (h == 'v' || h == 'w' || h == 'u' || h == 'n' || h == 'm') {
        if (h == 'w') i++;  // $wv
        boolean fresh = !named.containsKey(h);
        String name = named.computeIfAbsent(h, k -> k + "" + names++);
        b.append(name);
        if (fresh && (h == 'n' || h == 'm') && text.startsWith("int ", Math.max(0, i - 5))) { if (c == outer) { c = outer.child(); c.size = outer.size; } c.vars.add(new Var('I', name, false, false)); }
        continue;
      }
      if (h == '=') { b.append(lvalue(text.charAt(++i), c)); continue; }
      if (h == '%') { b.append(pick("3", "5", "9", "12", "25")); continue; }
      if (h == '#') {
        if (c.small) { b.append("(").append(leaf('I', c)).append(" & 7)"); continue; }
        if (p(12)) { b.append("s.ix("); flush(n, b); n.parts.add(expr('I', depth - 2, c)); b.append(" & 7)"); }
        else if (p(4)) { flush(n, b); n.parts.add(expr('I', depth - 1, c)); }
        else { b.append("("); flush(n, b); n.parts.add(expr('I', depth - 2, c)); b.append(" & 7)"); }
        continue;
      }
      flush(n, b);
      if (h == 'S') { Ctx d = c; if (text.contains("yield")) { d = c.child(); d.closed = true; } n.parts.add(block(depth - 1, d)); }
      else if (h == 'R') n.parts.add(expr(c.ret, 1, c));
      else {
        n.parts.add(expr(h, depth - 1, c));
      }
    }
    flush(n, b);
    if (c != outer) outer.size = Math.max(outer.size, c.size);
  }
  static void flush(Node n, StringBuilder b) { if (b.length() > 0) { n.parts.add(b.toString().replace("P.", "@P.").replace("P::", "@P::")); b.setLength(0); } }

  Object call(char t, int depth, Ctx c) {
    List<M> l = new ArrayList<>();
    for (int i = 0; i < c.limit; i++) { M m = methods.get(i); if (m.ret == t && m.kind != M.LONG) l.add(m); }
    if (c.self != null && c.self.kind == M.RECURSIVE && c.self.ret == t && !c.lambda) { l.add(c.self); l.add(c.self); }
    if (l.isEmpty()) return null;
    M m = l.get(r.nextInt(l.size()));
    Node n = node(cast(t, plain(t)));
    if (m == c.self) n.parts.add("(dp <= 0 ? " + plain(t) + " : ");
    n.parts.add("(");
    receiver(n, m, depth, c);
    n.parts.add(m.name + "(s");
    if (m.kind == M.RECURSIVE) n.parts.add(m == c.self ? ", dp - 1" : p(10) ? ", 40" : ", 3");
    for (char x : m.params) { n.parts.add(", "); n.parts.add(expr(x, depth - 2, c)); }
    n.parts.add(m == c.self ? ")))" : "))");
    if (m == c.self) n.parts.set(1, "(");
    return n;
  }
  void receiver(Node n, M m, int depth, Ctx c) {
    if (m.kind == M.VIRTUAL || m.kind == M.PRIVATE) { n.parts.add("((A) "); n.parts.add(expr('A', depth - 2, c)); n.parts.add(")."); }
    else if (m.kind == M.INTERFACE) { n.parts.add(expr('N', depth - 2, c)); n.parts.add("."); }
    else n.parts.add("@P.");
  }

  // ---- statements

  Node block(int depth, Ctx outer) {
    Ctx c = outer.child(); c.size = outer.size;
    Node all = node("");
    int k = depth <= 0 ? 1 : 1 + r.nextInt(3);
    for (int i = 0; i < k; i++) {
      Node n = node("");
      T x = choose('S', c);
      while (depth <= 0 && x.text.contains("$S")) x = choose('S', c);
      if (c.size > CAP && x.text.contains("$S")) continue;
      fill(n, x.text, depth, c); n.parts.add("\n");
      all.parts.add(n);
    }
    outer.size = c.size;
    return all;
  }

  Object method(M m, int limit, String modifiers, boolean body, String in) {
    Ctx c = new Ctx(); c.ret = m.ret; c.limit = limit; c.self = m; c.small = m.kind == M.SMALL;
    StringBuilder b = new StringBuilder("  " + modifiers + type(m.ret) + " " + m.name + "(S s");
    if (m.kind == M.RECURSIVE) { b.append(", int dp"); c.vars.add(new Var('I', "dp", false, true)); }
    for (int i = 0; i < m.params.length; i++) { b.append(", " + type(m.params[i]) + " p" + i); c.vars.add(new Var(m.params[i], "p" + i, false, true)); }
    if (!body) { out.add(b + ");\n"); return null; }
    out.add(b + ") {\n");
    if (in != null) {
      if (!in.equals("N0")) { c.vars.add(new Var('I', "this.x", true, false)); c.vars.add(new Var('J', "this.y", true, false)); }
      c.vars.add(new Var('A', in.equals("D0") || in.equals("N0") ? "s.a1" : "this", false, false)); c.vars.add(new Var('O', "((Object) this)", false, false));
    }
    if (m.kind == M.SMALL) { out.add("    return "); out.add(expr(m.ret, 2, c)); out.add(";\n  }\n"); return null; }
    out.add("    if (--s.fuel < 0) return " + plain(m.ret) + ";\n");
    int k = 3 + r.nextInt(6);
    for (int i = 0; i < k; i++) {
      char t = "IIIJJDFZTAABCNOOiijdyhVWcbs".charAt(r.nextInt(27)); String v = "a" + i;
      Node d = node(""); d.parts.add("    " + type(t) + " " + v + " = "); d.parts.add(expr(t, 1, c)); d.parts.add(";\n"); out.add(d);
      c.vars.add(new Var(t, v, true, false));
    }
    c.size = 0;
    if (in != null && m.kind == M.VIRTUAL && !in.equals("A") && p(60)) {
      Node n = node(""); n.parts.add("    s.t(super." + m.name + "(s"); for (char x : m.params) { n.parts.add(", "); n.parts.add(expr(x, 1, c)); } n.parts.add("));\n"); out.add(n);
    }
    if (m.kind == M.LONG) {
      out.add("    for (int n = 0; n < " + pick("1500", "4000", "900") + "; n++) {\n if ((n & 31) == 0) { s.fuel = 2; s.rearm(); }\n try {\n");
      Ctx d = c.child(); d.vars.add(new Var('I', "n", false, false)); d.limit = Math.min(limit, 6);
      out.add(block(2, d)); out.add("    } catch (RuntimeException e) { if ((n & 15) == 0) s.ex(e); } }\n");
    } else for (int i = 0, z = 1 + r.nextInt(3); i < z; i++) out.add(block(3, c));
    out.add("    s.t(" + "0" + ");\n    return "); c.size = Math.min(c.size, CAP - 20); out.add(expr(m.ret, 2, c)); out.add(";\n  }\n");
    return null;
  }

  // ---- the program

  void program() {
    int n = !focus.isEmpty() && OWN.containsAll(focus) ? 4 : 13 + r.nextInt(5);
    for (int i = 0; i < n; i++) {
      M m = new M(); m.name = "m" + i; m.ret = "IIIIJJDZTAON".charAt(r.nextInt(12));
      m.params = new char[p(12) ? 5 + r.nextInt(5) : r.nextInt(4)];
      for (int k = 0; k < m.params.length; k++) m.params[k] = "IIIJDTAOiVFZcN".charAt(r.nextInt(14));
      m.kind = i < 3 ? M.SMALL : i == n - 1 ? M.LONG : new int[]{M.STATIC, M.STATIC, M.VIRTUAL, M.VIRTUAL, M.INTERFACE, M.INTERFACE, M.RECURSIVE, M.PRIVATE, M.SMALL}[r.nextInt(9)];
      m.sync = m.kind != M.SMALL && m.kind != M.INTERFACE && p(25);
      methods.add(m);
    }
    out.add("import java.lang.invoke.*;\nimport java.util.*;\nimport java.util.concurrent.atomic.*;\nimport java.util.function.*;\nimport jdk.internal.misc.Unsafe;\n\n// jit/test/fuzz.sh, seed " + seed + "\n@SuppressWarnings(\"all\")\npublic final class " + P + " extends Rt.Prog {\n");
    out.add("  interface N0 { int g0(); "); bodies("N0"); out.add("  }\n");
    out.add("  static class A implements N0, Rt.Desc {\n    int x; long y; Object r; A n; boolean q; byte w; double e; volatile int v; String t;\n    A(int x) { this.x = x; y = x * 10000000019L; q = (x & 1) != 0; w = (byte) x; e = x / 8d; t = \"t\" + (x & 15); }\n"
      + "    int getX() { return x; }\n    long getY() { return y; }\n    double getE() { return e; }\n    boolean isQ() { return q; }\n    String getT() { return t; }\n    A getN() { return n; }\n    A self() { return this; }\n    void setX(int k) { x = k; }\n    void setR(Object k) { r = k; }\n    int plus(int k) { return x + k; }\n    public int g0() { return x; }\n"
      + "    public void d(Rt.H h, int depth) { h.v(x); h.v(y); h.v(q ? 1 : 0); h.v(w); h.v(e); h.v(v); h.v(t); h.o(r, depth); h.o(n, depth); }\n");
    bodies("A"); out.add("  }\n  static class B extends A {\n    int bx;\n    B(int x) { super(x); bx = x * 3; }\n    int getX() { return -x; }\n    A self() { return n; }\n");
    bodies("B"); out.add("  }\n  static final class C extends B {\n    C(int x) { super(x + 1); }\n    String getT() { return null; }\n    public int g0() { return bx; }\n");
    bodies("C"); out.add("  }\n  static final class D0 implements N0, Rt.Desc {\n    int x; long y;\n    D0(int x) { this.x = x; }\n    public int g0() { return x * 2; }\n    public void d(Rt.H h, int depth) { h.v(x); h.v(y); }\n");
    bodies("D0"); out.add("  }\n");
    for (int i = 0; i < n; i++) { M m = methods.get(i); if (m.kind == M.STATIC || m.kind == M.SMALL || m.kind == M.RECURSIVE || m.kind == M.LONG) method(m, i, (m.sync ? "static synchronized " : "static "), true, null); }
    nulls(); leaves(); usual(); loops();
    state(); support(n);
    out.add("}\n");
    for (int i = 0; i < out.size(); i++) if (out.get(i) instanceof String s) out.set(i, fix(s)); else fix((Node) out.get(i));
  }
  void fix(Node n) { for (int i = 0; i < n.parts.size(); i++) if (n.parts.get(i) instanceof String s) n.parts.set(i, fix(s)); else fix((Node) n.parts.get(i)); }
  String fix(String s) { return s.replace("@P", P).replace("(P.class)", "(" + P + ".class)"); }

  void bodies(String in) {
    for (int i = 0; i < methods.size(); i++) {
      M m = methods.get(i); String sync = m.sync ? "synchronized " : "";
      if (m.kind == M.VIRTUAL) { if (in.equals("A") || in.equals("B") && p(70) || in.equals("C") && p(40)) method(m, i, sync, true, in); }
      else if (m.kind == M.PRIVATE) { if (in.equals("A")) method(m, i, sync + (p(50) ? "private " : "final "), true, in); }
      else if (m.kind == M.INTERFACE) {
        // Known at N0 whether a default stands for A's or not: A always has one of its own, D0 half the time.
        if (in.equals("N0")) { m.rounds = p(50); if (m.rounds) method(m, i, "default ", true, "N0"); else method(m, i, "", false, null); }
        else if (in.equals("A") || in.equals("B") && p(40) || in.equals("D0") && (!m.rounds || p(50))) method(m, i, "public " + (p(25) ? "synchronized " : ""), true, in);
      }
    }
  }

  // ---- shapes of their own, from a stream of their own (the methods above stay a seed's when these change)

  /** For FUZZ_ONLY: with nothing but these, a program is little else. */
  static final Set<String> OWN = Set.of("null", "leave", "loop", "usual");
  final List<String[]> cases = new ArrayList<>();  // name, call
  SplittableRandom q;
  int q(int n) { return q.nextInt(n); }
  Node of(String alt, Object... parts) { Node n = node(alt); n.parts.addAll(Arrays.asList(parts)); return n; }

  // Small methods (class Q), few enough bytecodes to be compiled in their caller, that read, write and call through what a
  // field, an assignment, an array, an argument or another of them gave. A ring of four objects first; later with a null in it.
  record U(String name, char ret, boolean stat, boolean face) {}
  final List<U> small = new ArrayList<>(); int room; boolean making;

  Object ref(int depth, boolean stat) {
    String self = stat ? "p" : "this";
    if (depth <= 0 || --room < 0) { String[] a = stat ? new String[]{"p", "p", "p.next"} : new String[]{"next", "next", "next", "this.next", "p", "p", "there", "this", "fin"}; return a[q(a.length)]; }
    Object x = ref(depth - 1, stat);
    switch (q(making ? 9 : 16)) {
      case 0: case 1: return of(self, "", x, ".next");
      case 2: return of(self, "", x, ".there");
      case 3: return stat ? of(self, "(p = ", x, ")") : of(self, q(2) == 0 ? "(next = " : "(there = ", x, ")");
      case 4: return of(self, "(", x, ".next = ", ref(depth - 1, stat), ")");
      case 5: return of(self, "", x, ".all[k & 3]");
      case 6: return of(self, "((Q) ", x, ".o)");
      case 7: return of(self, "(k > 2 ? ", x, " : ", ref(depth - 1, stat), ")");
      case 8: return of(self, "", x, ".fin");
      case 9: case 10: return of(self, "", x, ".next()");
      case 11: return of(self, "same(", x, ")");
      case 12: if (!mt) return of(self, "(root = ", x, ")");
      case 13: return of(self, "new Q", q(3) == 0 ? "2(" : "(", x, ", ", val(0, stat), ")");
      default: Object c = small('Q', x, depth, stat); return c != null ? c : of(self, "", x, ".next()");
    }
  }
  Object small(char ret, Object x, int depth, boolean stat) {
    List<U> l = new ArrayList<>(); for (U u : small) if (u.ret == ret) l.add(u);
    if (l.isEmpty() || making) return null;
    U u = l.get(q(l.size())); Object p = ref(depth - 1, stat), v = val(depth - 1, stat); String alt = ret == 'Q' ? "p" : ret == 'V' ? "" : "k";
    if (u.stat) return of(alt, "Q." + u.name + "(", x, ", ", v, ")");
    return of(alt, u.face && q(2) == 0 ? "((QI) " : "(", x, ")." + u.name + "(", p, ", ", v, ")");
  }
  Object val(int depth, boolean stat) {
    if (depth <= 0 || --room < 0) { String[] a = stat ? new String[]{"k", "3", "p.i"} : new String[]{"k", "k", "i", "this.i", "i++", "next.i", "7"}; return a[q(a.length)]; }
    Object x = ref(depth, stat);
    switch (q(making ? 17 : 25)) {
      case 0: case 1: return of("k", "", x, ".i");
      case 2: return of("k", "", x, ".a[k & 3]");
      case 3: return of("k", "", x, ".a.length");
      case 4: return of("k", "", x, ".all.length");
      case 5: return of("k", "(int) ", x, ".j");
      case 6: return of("k", "", x, ".i++");
      case 7: return of("k", "(", x, ".i = ", val(depth - 1, stat), ")");
      case 8: return of("k", "(", x, ".i += ", val(depth - 1, stat), ")");
      case 9: return of("k", "(", val(depth - 1, stat), " + ", val(depth - 1, stat), ")");
      case 10: return of("k", "(int) ", x, ".d");
      case 11: return of("k", "", x, ".b");
      case 12: return of("k", "", x, ".v");
      case 13: return of("k", "(", x, " == ", ref(depth - 1, stat), " ? 1 : 2)");
      case 14: return of("k", "(", x, " instanceof Q2 ? 1 : 2)");
      case 15: return of("k", "", x, ".t.length()");
      case 16: return of("k", "(", x, ".a[k & 3] += ", val(depth - 1, stat), ")");
      case 17: case 18: return of("k", "", x, ".num()");
      case 19: return of("k", "", x, ".far()");
      default: Object c = small('I', x, depth, stat); return c != null ? c : of("k", "", x, ".num()");
    }
  }
  Object does(int depth, boolean stat) {
    Object x = ref(depth, stat);
    switch (q(making ? 14 : 18)) {
      case 0: case 1: return of("", x, ".i = ", val(1, stat), "; ");
      case 2: return of("", x, ".j ", q(2) == 0 ? "= " : "+= ", val(1, stat), "; ");
      case 3: return of("", x, ".d = ", val(1, stat), "; ");
      case 4: return of("", x, ".b = (byte) ", val(1, stat), "; ");
      case 5: return of("", x, ".next = ", ref(1, stat), "; ");
      case 6: return of("", x, ".o = ", ref(1, stat), "; ");
      case 7: return of("", x, ".all[k & 3] = ", ref(1, stat), "; ");
      case 8: return of("", x, ".a[k & 3] = ", val(1, stat), "; ");
      case 9: return of("", x, ".there = ", ref(1, stat), "; ");
      case 10: return of("", x, ".v = ", val(1, stat), "; ");
      case 11: case 12: return stat ? of("", "p.i = ", val(1, true), "; ") : of("", q(2) == 0 ? "i = " : "j = ", val(1, false), "; ");
      case 13: return of("", x, ".t = null; ");
      case 14: return of("", x, ".put(", val(1, stat), "); ");
      case 15: return of("", "if (k > 2) ", x, ".i = ", val(1, stat), "; ");
      default: Object c = small('V', x, depth, stat); return c != null ? of("", c, "; ") : of("", x, ".put(k); ");
    }
  }
  void body(U u) {
    room = 5 + q(4);
    if (u.ret == 'V' || q(4) == 0) out.add(does(2, u.stat));
    if (u.ret == 'V') { if (q(3) == 0) out.add(does(1, u.stat)); return; }
    out.add("return "); out.add(u.ret == 'Q' ? ref(2, u.stat) : val(2, u.stat)); out.add("; ");
  }

  void nulls() {
    q = new SplittableRandom(new Random(seed * 7000003L + 1).nextLong()); small.clear();
    List<String> face = new ArrayList<>(); int n = 6 + q(4);
    out.add("  static class Q implements QI {\n    final int id; final Q fin; int i; long j = 5; double d = .5; byte b; volatile int v; Object o; int[] a; Q next, all[]; volatile Q there; String t = \"t\"; static Q root;\n"
      + "    Q(int id) { this.id = id; fin = this; i = id * 3; a = new int[]{id, 2, 3, 4}; all = new Q[4]; }\n    Q next() { return next; }\n    int num() { return i; }\n    int far() { return next.num(); }\n    static Q same(Q p) { return p; }\n    void put(int k) { i = k; }\n    Q(Q p, int k) { id = 100 + k; fin = p; ");
    // Constructors: fields written, final ones too, then what may throw.
    making = true; room = 6; out.add(does(1, false)); out.add(does(2, false)); out.add("}\n"); making = false;
    int over = out.size();
    for (int k = 0; k < n; k++) {
      boolean stat = q(5) == 0; U u = new U("w" + k, k < 3 ? "QIV".charAt(k) : "QIIIVV".charAt(q(6)), stat, !stat && q(3) == 0); String kind = u.stat ? "static " : u.face ? "public " : q(5) == 0 ? "final " : q(12) == 0 ? "synchronized " : "";
      String head = (u.ret == 'Q' ? "Q " : u.ret == 'I' ? "int " : "void ") + u.name + "(Q p, int k)";
      out.add("    " + kind + head + " { "); body(u); out.add("}\n"); small.add(u);
      if (u.face) face.add(head);
    }
    out.add("    static Q[] ring(int i, int k, boolean two) {\n      Q[] n = new Q[4]; for (int x = 0; x < 4; x++) n[x] = two && (x + i & 1) == 0 ? new Q2(x) : new Q(x);\n"
      + "      for (int x = 0; x < 4; x++) { Q m = n[x]; m.next = n[x + 1 & 3]; m.there = n[x + 2 & 3]; m.o = n[x + 3 & 3]; for (int y = 0; y < 4; y++) m.all[y] = n[x + y & 3]; }\n"
      + "      if (i >= 30 && k % 3 != 1) { Q m = n[i + k & 3]; switch ((i * 5 + k) % 9) { case 0: case 1: case 2: m.next = null; break; case 3: m.there = null; break; case 4: m.o = i % 2 == 0 ? null : \"no\"; break; case 5: m.all = null; break; case 6: m.a = null; break; case 7: m.all[k & 3] = null; break; default: for (Q z : n) z.next = null; } }\n"
      + "      " + (mt ? "" : "root = n[3]; ") + "return n;\n    }\n    static int id(Object q) { return q == null ? -1 : q instanceof Q z ? z.id : -2; }\n"
      + "    static void fold(S s, Q[] n) { for (Q m : n) { s.t(m.i * 31L + m.j); s.t(id(m.next) * 7 + id(m.there) * 77 + id(m.o) * 777 + m.b); s.t((long) (m.d * 4) + m.v); if (m.a != null) for (int x : m.a) s.t(x); if (m.all != null) for (Q x : m.all) s.t(id(x)); } " + (mt ? "" : "s.t(id(root)); ") + "}\n  }\n");
    out.add("  static class Q2 extends Q {\n    Q2(int id) { super(id); }\n    Q next() { return there; }\n    int num() { return -i; }\n    Q2(Q p, int k) { super(p, k + 1); ");
    making = true; room = 5; out.add(does(2, false)); out.add("}\n"); making = false;
    List<U> all = new ArrayList<>(small); small.clear();
    for (int k = 0; k < n; k++) {
      U u = all.get(k); boolean fin = false; for (Object o : out.subList(over, out.size())) if (o instanceof String x && x.startsWith("    final ") && x.contains(" " + u.name + "(")) fin = true;
      if (!u.stat && !fin && q(3) == 0) { out.add("    public " + (u.ret == 'Q' ? "Q " : u.ret == 'I' ? "int " : "void ") + u.name + "(Q p, int k) { "); body(u); out.add("}\n"); }
      small.add(u);
    }
    out.add("  }\n  interface QI { "); for (String f : face) out.add(f + "; "); out.add("}\n");
    int count = focus.contains("null") ? 6 : 2;
    for (int c = 0; c < count; c++) {
      int late = q(3) * 20;  // when the second class is first seen
      StringBuilder b = new StringBuilder(); List<Object> calls = new ArrayList<>();
      for (int x = 0; x < 3; x++) {
        U u = small.get(Math.max(0, n - 1 - q(4))); String on = u.stat ? "Q." + u.name + "(g, k)" : (u.face && q(2) == 0 ? "((QI) g)." : "g.") + u.name + "(p, k)", d = "d" + c + "_" + x; boolean direct = q(3) == 0;
        String type = u.ret == 'Q' ? "Q" : u.ret == 'I' ? "int" : "void";
        if (!direct) b.append("  static " + type + " " + d + "(Q g, Q p, int k) { " + (u.ret == 'V' ? "" : "return ") + on + "; }\n");
        String call = direct ? on : d + "(g, p, k)";
        calls.add(of("", "      n = Q.ring(i, k, i >= " + late + "); g = i >= 30 && (i + k) % 11 == 0 ? null : n[0]; p = i >= 30 && (i + k) % 4 == 0 ? null : n[k & 3];\n      try { " + (u.ret == 'V' ? call + ";" : u.ret == 'I' ? "s.t(" + call + ");" : "s.t(Q.id(" + call + "));") + " } catch (RuntimeException e) { s.ex(e); }\n      Q.fold(s, n);\n"));
      }
      out.add(b + "  static int u" + c + "(S s, int i) {\n    Q[] n; Q g, p;\n    for (int k = 0; k < 6; k++) {\n"); out.addAll(calls); out.add("    }\n    return i;\n  }\n");
      cases.add(new String[]{"u" + c, "u" + c + "(s, i)"});
    }
  }

  // Calls with locks held, several deep, left by an exception; in a snapshot run a thread is parked at their bottom.
  void leaves() {
    q = new SplittableRandom(new Random(seed * 7000003L + 2).nextLong()); int count = focus.contains("leave") ? 6 : 3;
    for (int c = 0; c < count; c++) {
      String K = "K" + c; int deep = 1 + q(4);
      out.add("  static class " + K + " {\n    final int id; " + K + " other; int n;\n    " + K + "(int id) { this.id = id; }\n");
      boolean below = false;  // whether the level below is static
      for (int l = 0; l <= deep; l++) {
        Object in = l == 0 ? of("s.stop(i)", pickQ("s.stop(i)", "s.stop(i)", "(s.stop(1) + bad(i))", "(s.stop(1) + (i % 3 == 1 ? 4 : other.none.length))", "(s.stop(1) + new int[2][i % 3 == 1 ? 0 : 2 + i].length + new int[1][i % 3 == 1 ? 0 : 1 + i])".replace("new int[2][i % 3 == 1 ? 0 : 2 + i].length + new int[1][i % 3 == 1 ? 0 : 1 + i]", "new int[1][1][i % 3 == 1 ? 0 : i + 1].length")))
          : of("s.stop(i)", below ? K + "." : pickQ("this.", "o.", "other.", "this.", ""), "l" + (l - 1) + "(s, i, " + pickQ("o", "this", "other", "o") + ", 3)");
        boolean stat = l > 0 && l < deep && q(7) == 0;  // one lock for all threads
        String me = "l" + l, head = "int " + me + "(S s, int i, " + K + " o, int dp) { "; Object[] b;
        if (stat) { in = of("s.stop(i)", l - 1 >= 0 && below ? K + "." : "o.", "l" + (l - 1) + "(s, i, o.other, 3)"); b = new Object[]{"static synchronized " + head + "return ", in, " + 1; }"}; }
        else switch (q(17)) {
          case 0: case 1: b = new Object[]{"synchronized " + head + "return ", in, " + id; }"}; break;
          case 2: b = new Object[]{"synchronized " + head + "double z = i * .5; long w = i; int r = ", in, "; n++; return r + (int) z + (int) w; }"}; break;
          case 3: b = new Object[]{head + "synchronized (this) { return ", in, " + id; } }"}; break;
          case 4: b = new Object[]{head + "synchronized (o) { n++; return ", in, "; } }"}; break;
          case 5: b = new Object[]{head + "int r; synchronized (this) { synchronized (o) { r = ", in, "; } n++; } return r; }"}; break;
          case 6: case 7: b = new Object[]{"synchronized " + head + "return dp > 0 ? " + me + "(s, i, o, dp - 1) + 1 : ", in, "; }"}; break;
          case 8: b = new Object[]{head + "return ", in, " * 2; }"}; break;
          case 9: b = new Object[]{"synchronized " + head + "try { return ", in, "; } finally { n += 2; s.t(n); } }"}; break;
          case 10: b = new Object[]{"synchronized " + head + "try { return ", in, "; } catch (ArithmeticException e) { return -1; } }"}; break;
          case 11: b = new Object[]{"synchronized " + head + "try { synchronized (o) { return ", in, "; } } catch (IllegalStateException e) { n++; throw new RuntimeException(\"w\" + n, e); } }"}; break;
          case 12: b = new Object[]{head + "Object x = new Object(), y = new int[1]; synchronized (this) { synchronized (o) { synchronized (x) { synchronized (y) { synchronized (this) { synchronized (x) { return ", in, "; } } } } } } }"}; break;
          case 13: b = new Object[]{head + "int r = 0; for (int k = 0; k < 3; k++) synchronized (o) { if (k < 2) { n++; continue; } r = ", in, "; } return r; }"}; break;
          case 14: b = new Object[]{"synchronized " + head + "synchronized (s.gate) { return ", in, " + n; } }"}; break;
          case 15: b = new Object[]{head + "try { synchronized (this) { return ", in, "; } } catch (IllegalStateException | NullPointerException e) { s.ex(e); s.t(Thread.holdsLock(this) ? 1 : 0); throw e; } }"}; break;
          default: b = new Object[]{"synchronized " + head + "synchronized (this) { n++; } int r = dp > 1 ? " + me + "(s, i, o, 1) : ", in, "; synchronized (o) { n--; } return r; }"};
        }
        out.add("    "); for (Object x : b) out.add(x); out.add("\n"); below = stat;
      }
      out.add("    int[] none;\n    static int bad(int i) { if (i % 3 != 1) throw new IllegalStateException(\"bad\" + i); return i; }\n  }\n"
        + "  static Object l" + c + "x(S s, int i) {\n    " + K + " a = new " + K + "(1), b = new " + K + "(2); a.other = b; b.other = a; Object r = null;\n    for (int k = 0; k < 4; k++) {\n"
        + "      try { r = a.l" + deep + "(s, i, b, 3); } catch (RuntimeException e) { s.ex(e); r = \"threw\"; }\n      s.t(Thread.holdsLock(a) || Thread.holdsLock(b) || Thread.holdsLock(" + K + ".class) || Thread.holdsLock(s.gate) ? 1 : 0);\n"
        + "      if (s.parked) { s.parked = false; s.t(Rt.free(a)); s.t(Rt.free(b)); s.t(Rt.free(" + K + ".class)); }\n    }\n    s.t(a.n * 100 + b.n);\n    return r;\n  }\n");
      cases.add(new String[]{"l" + c + "x", "l" + c + "x(s, i)"});
    }
  }
  String pickQ(String... x) { return x[q(x.length)]; }

  // Calls that meet one class for a while, then others: some at once, some for the first time (loaded then), a null, a mix.
  // The methods are small enough to be compiled in place of the call, and read, write, throw, call one another and compare.
  void usual() {
    q = new SplittableRandom(new Random(seed * 7000003L + 4).nextLong()); int count = focus.contains("usual") ? 6 : 2;
    for (int c = 0; c < count; c++) {
      String I = "I" + c, G = "G" + c; boolean abs = q(3) == 0; int kinds = 4, change = 20 + q(50), back = q(3) == 0 ? change + 8 + q(12) : 1000;
      out.add("  " + (abs ? "static abstract class " : "interface ") + I + " { ");
      String own = abs ? "abstract " : ""; boolean def = q(2) == 0;
      out.add(own + "int f(S s, int k); " + own + "Object g(" + I + " o, int k); " + own + "void h(int k); " + (abs ? "" : def ? "default " : "") + (abs || def ? "int d(int k) { return k * 3 + f(null, k); } " : "int d(int k); ") + "}\n");
      for (int x = 0; x < kinds; x++) {
        String me = G + "_" + x; boolean sub = x > 0 && q(3) == 0;  // of the one before it
        out.add("  static class " + me + (sub ? " extends " + G + "_" + (x - 1) : (abs ? " extends " : " implements ") + I) + " {\n    int n" + x + " = " + (x + 2) + "; long w" + x + "; " + I + " to" + x + " = this; int[] a" + x + " = new int[4]; Object o" + x + " = \"g" + x + "\";\n");
        String n = "n" + x, to = "to" + x, a = "a" + x, w = "w" + x, o = "o" + x;
        String[] f = {"return " + n + " + k;", "return " + n + " += k;", "return " + a + "[k & 3]++ + " + n + ";", "return " + a + "[k % 5];", "return k == 5 ? " + n + " / (k - 5) : k;", "if (k == 6) throw new IllegalStateException(\"" + me + "\" + k); return " + n + ";",
          "return (int) (" + w + " += k * 7L);", "return s == null ? 1 : s.i0 + " + n + ";", "return s.i1 ^ k;", "return " + to + " == this ? k : " + to + ".f(s, k) + 1;", "return " + o + ".hashCode() + k;", "return ((String) " + o + ").length();", "synchronized (this) { return ++" + n + "; }", "return new int[k + 1].length + " + n + ";", "int r = 0; for (int m = 0; m < k; m++) r += m; return r;"};
        String[] g = {"return this;", "return o;", "return " + to + ";", "return o == this ? " + o + " : o;", "return " + o + " = k > 3 ? \"q\" : " + o + ";", "return o.g(null, k);".replace("o.g(null, k)", "k > 2 ? o : o.g(this, k + 3)"), "return Integer.valueOf(k);", "return " + a + ";"};
        String[] h = {"" + n + " = k;", "" + n + "++; " + w + "--;", "" + a + "[k] = k;", "if (k == 7) " + to + " = null; else " + to + " = this;", "", "" + to + ".hashCode(); " + n + " ^= k;", "" + o + " = null;"};
        if (x == 0 || !sub || q(2) == 0) out.add("    public int f(S s, int k) { " + pickQ(f) + " }\n");
        if (x == 0 || !sub || q(2) == 0) out.add("    public Object g(" + I + " o, int k) { " + pickQ(g) + " }\n");
        if (x == 0 || !sub || q(2) == 0) out.add("    public void h(int k) { " + pickQ(h) + " }\n");
        if (!abs && !def || q(4) == 0) out.add("    public int d(int k) { return " + n + " * k; }\n");
        if (q(3) == 0) out.add("    public int hashCode() { return " + (x + 40) + " + " + n + "; }\n    public boolean equals(Object z) { return z instanceof " + me + "; }\n"); else if (!sub) out.add("    public int hashCode() { return " + (x + 60) + "; }\n");
        out.add("  }\n");
      }
      // The four classes at the round's turn: one only, another only, then all.
      out.add("  static " + I + " t" + c + "(int x) { return switch (x) { case 0 -> new " + G + "_0(); case 1 -> new " + G + "_1(); case 2 -> new " + G + "_2(); default -> new " + G + "_3(); }; }\n");
      boolean apart = q(2) == 0; String on = pickQ("v.f(s, k)", "v.d(k)", "v.f(s, k) + v.d(k)", "v.hashCode() + v.f(s, k)", "u.apply(v, k)", "(v.equals(p) ? 1 : 2)");
      if (apart) out.add("  static int z" + c + "(S s, " + I + " v, " + I + " p, java.util.function.BiFunction<" + I + ", Integer, Integer> u, int k) { return " + on + "; }\n");
      out.add("  static Object v" + c + "x(S s, int i) {\n    " + I + " v = null, p = t" + c + "(0); int r = i; java.util.function.BiFunction<" + I + ", Integer, Integer> u = i < " + (change + 5) + " ? (a, b) -> a.d(b) : (a, b) -> a.d(b) - i;\n    for (int k = 0; k < 8; k++) {\n"
        + "      int x = i < " + change + " ? 0 : i < " + (change + 6) + " ? 1 : i < " + back + " ? (i * 5 + k * 3 >> 1) & 3 : 0;\n      v = i > " + change + " && (i + k) % 13 == 0 ? null : k > 0 && (k & 1) == 0 && v != null && x == 0 ? v : t" + c + "(x);\n"
        + "      try { r = r * 31 + (" + (apart ? "z" + c + "(s, v, p, u, k)" : on) + "); } catch (RuntimeException e) { s.ex(e); }\n"
        + "      try { v.h(k); Object y = v.g(p, k); s.t(y == v ? 1 : y == p ? 2 : y instanceof String ? 3 : y instanceof Integer ? 4 : y instanceof int[] ? 5 : y == null ? 6 : 7); " + pickQ("p = v;", "s.t(v.hashCode());", "s.t(v.equals(p) ? 1 : 0);", "if (k == 3) s.churn(400);") + " } catch (RuntimeException e) { s.ex(e); }\n    }\n    return r;\n  }\n");
      cases.add(new String[]{"v" + c + "x", "v" + c + "x(s, i)"});
    }
  }

  // Loops entered in the interpreter, once or nearly, that hold locks and end by an exception, or catch some.
  void loops() {
    q = new SplittableRandom(new Random(seed * 7000003L + 3).nextLong()); int count = focus.contains("loop") ? 4 : 1;
    for (int c = 0; c < count; c++) {
      int at = 3000 + q(3000); boolean outer = q(2) == 0, own = q(3) == 0, sync = q(3) == 0;
      Object bad = of("throw new IllegalStateException(\"at\" + n);", pickQ("throw new IllegalStateException(\"at\" + n);", "arr[n]++;", "x += none.next.i;", "x += step(o, n, true);", "x += ((int[]) keep)[0];", "x /= n - n;", "arr = null;", "o.put(none, n);"));
      Object work = of("", pickQ("", "x += step(o, n, false); ", "if ((n & 1023) == 7) s.churn(2000); ", "if (n % 3 == 0) continue; ", "synchronized (o) { lk[0]++; } ", "for (int m = 0; m < 3; m++) x += m; ", "keep = (n & 1) == 0 ? \"e\" + n : keep; "));
      Object caught = q(3) == 0 ? of("", "if (n % 1000 == 9) try { synchronized (o) { step(o, n, true); } } catch (RuntimeException e) { x += 5; lk[0]++; } ") : "";
      out.add("  static class Y" + c + " {\n    int i; Y" + c + " next;\n    void put(Y" + c + " p, int k) { i = k; p.i = k + 1; }\n    static long step(Y" + c + " o, int n, boolean bad) { o.i += n; if (bad) throw new ArithmeticException(\"step\" + n); return o.i; }\n"
        + "    " + (sync ? "synchronized " : "") + "long run(S s, int i, Y" + c + " o, int[] lk) {\n      long x = i; double d = 1; float f = 2; Object keep = \"k\" + i; int[] arr = new int[16]; Y" + c + " none = null; int end = " + at + " + i;\n      "
        + (outer ? "synchronized (this) { " : "") + "for (int n = 0; n < 9000; n++) {\n        " + (own ? "Object z = new int[]{n}; synchronized (z) { " : "") + "synchronized (o) {\n          x = x * 31 + n; d += .5; f = f * .5f + n; arr[n & 15] += n; ");
      out.add(work); out.add(caught); out.add("\n          if (n == end && i != 1) { lk[1] = (int) x; "); out.add(bad); out.add(" }\n        }" + (own ? " }" : "") + "\n      }" + (outer ? " }" : "") + "\n      return x + (long) d + (long) f + arr[3] + keep.hashCode() * 0;\n    }\n  }\n"
        + "  static Object o" + c + "x(S s, int i) {\n    Y" + c + " a = new Y" + c + "(), b = new Y" + c + "(); int[] lk = new int[2]; Object r;\n    try { r = a.run(s, i, b, lk); } catch (RuntimeException e) { s.ex(e); r = \"threw\"; }\n"
        + "    s.t(Thread.holdsLock(a) || Thread.holdsLock(b) ? 1 : 0); s.t(lk[0]); s.t(lk[1]); s.t(a.i * 7L + b.i); s.t(Rt.free(a)); s.t(Rt.free(b));\n    return r;\n  }\n");
      cases.add(new String[]{"o" + c + "x", "o" + c + "x(s, i)"});
    }
  }

  void state() {
    String[] f = {"int i0 = 3 + k", "int i1 = k * 77", "int i2 = -k", "volatile int vi = k", "long l0 = k * 123456789012L", "long l1 = 5", "volatile long vl = k", "float f0 = k / 3f", "double d0 = k / 7d", "double d1 = 1e10", "boolean z0 = (k & 1) == 0", "char c0 = (char) (97 + k)", "short h0 = (short) (k * 999)", "byte y0 = (byte) (k * 31)", "String t0 = \"s\" + k", "String t1 = \"ab\"",
      "Object o0 = \"obj\" + k", "Object o1 = new int[]{k}", "volatile Object vo = \"vo\"", "A a0 = new A(k)", "A a1 = new B(k + 2)", "B b1 = new C(k)", "C c1 = new C(k + 9)", "N0 n0 = new D0(k)", "N0 n1 = new A(k + 4)", "int[] ia = {1, 2, 3, 4, 5, 6, 7, k}", "int[] ib = {k, -1, 9, 8, 7, 6, 5, 4}", "long[] la = {1, -2, 3, 4, 5, 6, 7, k}", "float[] fa = {k, 1, 2, 3, 4, 5, 6, 7}", "double[] da = {k, .5, 2, 3, 4, 5, 6, 7}",
      "byte[] ya = {1, 2, 3, 4, 5, 6, 7, (byte) k}", "char[] ca = {'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h'}", "short[] ka = {1, 2, 3, 4, 5, 6, 7, 8}", "boolean[] za = {true, false, true, false, true, false, true, z}", "Object[] oa = {\"x\", new A(1), new int[2], null, new B(k), \"y\", new Object[1], new D0(6)}", "A[] aa = k % 4 == 1 ? new B[]{new B(1), new C(2), new B(3), null, new B(4), new B(5), new B(6), new B(7)} : new A[]{new A(1), new B(2), new C(3), null, new A(4), new A(5), new A(6), new A(7)}",
      "Object lk = new Object()", "Object lk2 = new int[1]", "AtomicInteger ai = new AtomicInteger(k)", "AtomicLong al = new AtomicLong(-k)", "AtomicReference<Object> ar = new AtomicReference<>(\"ar\")", "AtomicBoolean ab = new AtomicBoolean()", "AtomicIntegerArray aia = new AtomicIntegerArray(8)", "Object[] ob = {\"o\", null, new A(3), new int[1]}", "long[] ua = {k, -k, 0x0123456789abcdefL, 77, 5}", "IntUnaryOperator fi = kq -> kq - 1"};
    List<String> l = new ArrayList<>(Arrays.asList(f)); StringBuilder decl = new StringBuilder(), init = new StringBuilder();
    for (int i = l.size() - 1; i > 0; i--) Collections.swap(l, i, r.nextInt(i + 1));
    for (String x : l) {
      int eq = x.indexOf(" = "); String d = x.substring(0, eq), v = x.substring(eq + 3), name = d.substring(d.lastIndexOf(' ') + 1), ty = d.substring(0, d.lastIndexOf(' ')).replace("volatile ", "");
      if (v.startsWith("{")) v = "new " + ty + v;
      decl.append("    " + d + ";\n"); init.append("      " + name + " = " + v + ";\n");
    }
    out.add("  static final class S extends Rt.SB {\n" + decl + "    S(int k) {\n      boolean z = k > 2;\n" + init + "    }\n    void fold(Rt.H h) {\n");
    for (String x : new String[]{"i0", "i1", "i2", "vi", "l0", "l1", "vl", "(double) f0", "d0", "d1", "z0 ? 1 : 0", "(int) c0", "(int) h0", "(int) y0", "t0", "t1", "ai.get()", "al.get()", "ab.get() ? 1 : 0"}) out.add("      h.v(" + x + ");\n");
    for (String x : new String[]{"o0", "o1", "vo", "a0", "a1", "b1", "c1", "n0", "n1", "ia", "ib", "la", "fa", "da", "ya", "ca", "ka", "za", "oa", "aa", "ar.get()", "ua", "ob"}) out.add("      h.o(" + x + ", 1);\n");
    out.add("      for (int i = 0; i < 8; i++) h.v(aia.get(i));\n    }\n    void held(Rt.H h) {\n      for (Object o : new Object[]{lk, lk2, gate, this, a0, a1, b1, c1, n0, n1, ia, ib, oa, aa, " + P + ".class}) if (o != null && Thread.holdsLock(o)) h.v(\"HELD\");\n    }\n  }\n");
  }

  void support(int n) {
    StringBuilder b = new StringBuilder(), reset = new StringBuilder(), fold = new StringBuilder();
    List<Character> keys = new ArrayList<>(FIELDS.keySet()); Collections.sort(keys);
    for (char t : keys) for (String x : FIELDS.get(t)) { b.append("  static " + type(t) + " g" + x + ";\n"); reset.append("g" + x + " = q." + x + "; "); fold.append(primitive(t) ? t == 'Z' ? "h.v(g" + x + " ? 1 : 0); " : t == 'F' || t == 'D' ? "h.v((double) g" + x + "); " : "h.v((long) g" + x + "); " : "h.o(g" + x + ", 1); "); }
    b.append("  static long sh; static final AtomicInteger SHI = new AtomicInteger(); static final AtomicLong SHJ = new AtomicLong(); static long shv;\n"
      + "  static final Unsafe U = Unsafe.getUnsafe();\n  static final long OI = U.objectFieldOffset(S.class, \"i1\"), OJ = U.objectFieldOffset(S.class, \"l1\"), OO = U.objectFieldOffset(S.class, \"o1\"), OD = U.objectFieldOffset(S.class, \"d1\"), OZ = U.objectFieldOffset(S.class, \"z0\"), UI = U.arrayBaseOffset(long[].class), UV = U.arrayBaseOffset(Object[].class), US = U.arrayIndexScale(Object[].class);\n"
      + "  static final VarHandle VI, VJ, VO, VSH, VAI = MethodHandles.arrayElementVarHandle(int[].class), VAJ = MethodHandles.arrayElementVarHandle(long[].class), VAO = MethodHandles.arrayElementVarHandle(Object[].class);\n  static final MethodHandle MS, MV, MG;\n"
      + "  static {\n    try {\n      MethodHandles.Lookup l = MethodHandles.lookup();\n      VI = l.findVarHandle(S.class, \"vi\", int.class); VJ = l.findVarHandle(S.class, \"vl\", long.class); VO = l.findVarHandle(S.class, \"vo\", Object.class); VSH = l.findStaticVarHandle(" + P + ".class, \"shv\", long.class);\n"
      + "      MS = l.findStatic(" + P + ".class, \"twice\", MethodType.methodType(int.class, int.class)); MV = l.findVirtual(A.class, \"plus\", MethodType.methodType(int.class, int.class)); MG = l.findGetter(A.class, \"x\", int.class);\n    } catch (ReflectiveOperationException e) { throw new Error(e); }\n  }\n"
      + "  static final Class<?>[] CL = {Object.class, A.class, B.class, N0.class, String.class, int[].class, Object[].class, C.class};\n  static int twice(int q) { return 2 * q; }\n"
      + "  static N0 nl(int k) { return new A(k); }\n  static int mhStat(int k) { try { return (int) MS.invokeExact(k); } catch (Throwable t) { throw new Error(t); } }\n"
      + "  static int mhVirt(A a, int k) { if (a == null && !Rt.STRICT) throw new NullPointerException(\"handle\"); /* JitProbeHandleGc */ try { return (int) MV.invokeExact(a, k); } catch (RuntimeException e) { throw e; } catch (Throwable t) { throw new Error(t); } }\n  static int mhGet(A a) { try { return (int) MG.invokeExact(a); } catch (RuntimeException e) { throw e; } catch (Throwable t) { throw new Error(t); } }\n"
      + "  Rt.SB fresh(int k) { return new S(k); }\n  boolean threads() { return " + mt + "; }\n  void reset() { S q = new S(5); " + reset + "sh = 0; shv = 0; SHI.set(0); SHJ.set(0); }\n  void statics(Rt.H h) { " + fold + "shared(h); }\n  void shared(Rt.H h) { h.v(sh); h.v(shv); h.v(SHI.get()); h.v(SHJ.get()); }\n  String[] cases() { return new String[]{");
    for (M m : methods) b.append("\"" + m.name + "\", ");
    for (String[] x : cases) b.append("\"" + x[0] + "\", ");
    b.append("}; }\n  int rounds(int m) { return m == " + (n - 1) + " ? 3 : m >= " + (n + cases.stream().filter(x -> !x[0].startsWith("o")).count()) + " ? 4 : 0; }\n  Object call(int m, Rt.SB sb, int i) {\n    S s = (S) sb;\n    switch (m) {\n");
    for (int i = 0; i < n; i++) {
      M m = methods.get(i); StringBuilder a = new StringBuilder("s"); if (m.kind == M.RECURSIVE) a.append(", i % 7");
      for (char x : m.params) a.append(", " + (x == 'I' ? "i" : "s." + FIELDS.get(x)[0]));
      String on = m.kind == M.VIRTUAL || m.kind == M.PRIVATE ? "(i % 3 == 0 ? s.a0 : i % 3 == 1 ? s.a1 : (A) s.c1)." : m.kind == M.INTERFACE ? "(i % 2 == 0 ? s.n0 : s.n1)." : "";
      b.append("      case " + i + ": return " + on + m.name + "(" + a + ");\n");
    }
    for (int i = 0; i < cases.size(); i++) b.append("      case " + (n + i) + ": return " + cases.get(i)[1] + ";\n");
    b.append("    }\n    return null;\n  }\n");
    out.add(b.toString());
  }

  public static void main(String[] a) { System.out.print(new FuzzGen(Integer.parseInt(a[0]), Set.of()).source(new BitSet())); }
}
