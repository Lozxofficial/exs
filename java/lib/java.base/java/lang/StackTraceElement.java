package java.lang;

import java.util.Objects;

public final class StackTraceElement implements java.io.Serializable {
    private final String declaringClass, methodName, fileName;
    private final int lineNumber;

    public StackTraceElement(String declaringClass, String methodName, String fileName, int lineNumber) {
        this.declaringClass = Objects.requireNonNull(declaringClass, "Declaring class is null");
        this.methodName = Objects.requireNonNull(methodName, "Method name is null");
        this.fileName = fileName;
        this.lineNumber = lineNumber;
    }

    public String getFileName() {
        return fileName;
    }

    public int getLineNumber() {
        return lineNumber;
    }

    public String getClassName() {
        return declaringClass;
    }

    public String getMethodName() {
        return methodName;
    }

    public String getModuleName() {
        return declaringClass.startsWith("java.") ? "java.base" : null;
    }

    public boolean isNativeMethod() {
        return lineNumber == -2;
    }

    public String toString() {
        String where = isNativeMethod() ? "(Native Method)"
                : fileName == null ? "(Unknown Source)"
                : lineNumber >= 0 ? "(" + fileName + ":" + lineNumber + ")" : "(" + fileName + ")";
        String module = getModuleName();
        return (module != null ? module + "/" : "") + declaringClass + "." + methodName + where;
    }

    public boolean equals(Object obj) {
        return obj instanceof StackTraceElement e && e.lineNumber == lineNumber
                && declaringClass.equals(e.declaringClass) && methodName.equals(e.methodName)
                && Objects.equals(fileName, e.fileName);
    }

    public int hashCode() {
        return 31 * declaringClass.hashCode() + 31 * methodName.hashCode() + Objects.hashCode(fileName) + lineNumber;
    }
}
