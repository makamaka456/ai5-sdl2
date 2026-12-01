import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.address.*;
import java.io.*;
public class Dec2 extends GhidraScript {
  public void run() throws Exception {
    String[] args = getScriptArgs();
    PrintWriter w = new PrintWriter(new FileWriter(args[0]));
    DecompInterface d = new DecompInterface(); d.openProgram(currentProgram);
    for (int i = 1; i < args.length; i++) {
      Address a = toAddr(args[i]);
      Function f = getFunctionAt(a);
      if (f == null) { disassemble(a); f = createFunction(a, null); }
      if (f == null) { w.println("// no function at " + args[i]); continue; }
      DecompileResults r = d.decompileFunction(f, 120, monitor);
      w.println("// ===== " + args[i]); w.println(r.getDecompiledFunction() == null ? "fail" : r.getDecompiledFunction().getC());
    }
    w.close();
  }
}
