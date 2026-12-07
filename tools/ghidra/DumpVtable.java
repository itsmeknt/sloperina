// Dump a class's vtable and decompile what each slot points at.
//
//   analyzeHeadless <projdir> <projname> -import <main.elf> -noanalysis \
//       -scriptPath <this folder> -postScript DumpVtable.java <vtable address> [last slot]
//
// In the GUI, with the program open: Window > Script Manager > run DumpVtable.java. It takes its arguments from
// /tmp/dumpvtable_args when none are passed (the GUI never asks), else it does 0x4afd250:
//     echo "0x49798e0 64" > /tmp/dumpvtable_args            (address, last slot, min body instructions)
// Only functions with a real body are decompiled (the name and attribute getters of a vtable are one-liners), and
// everything also goes to /tmp/vtable_<address>.txt.
// A vtable's slots are function pointers; the ones that matter for a node class are the per-frame calc and the
// conditions it is made of, which is what this prints, one function at a time, with its instructions' count.
import ghidra.app.cmd.disassemble.DisassembleCommand;
import ghidra.app.cmd.function.CreateFunctionCmd;
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.Instruction;
import java.io.FileWriter;
import java.io.PrintWriter;

public class DumpVtable extends GhidraScript {
  @Override
  public void run() throws Exception {
    // Run with no arguments from the GUI: node 125's class in the OoT engine's build, all 64 slots.
    String[] args = getScriptArgs();
    if (args.length == 0) { /* (the GUI passes none: read them from a file instead) */
      java.io.File spec = new java.io.File("/tmp/dumpvtable_args");
      if (spec.exists()) {
        String line = new String(java.nio.file.Files.readAllBytes(spec.toPath())).trim();
        if (!line.isEmpty()) {
          args = line.split("\\s+");
        }
      }
    }
    Address vtable = toAddr(args.length > 0 ? args[0] : "0x4afd250");
    int last = args.length > 1 ? Integer.parseInt(args[1]) : 64;
    long minBody = args.length > 2 ? Long.parseLong(args[2]) : 40; /* (0 prints even the one-line getters) */
    // Everything also goes to a file, so the console never has to be copied out by hand.
    out = new PrintWriter(new FileWriter("/tmp/vtable_" + Long.toHexString(vtable.getOffset()) + ".txt"));
    println("vtable " + vtable + " (" + last + " slots)");
    for (int slot = 0; slot < last; slot++) {
      Address at = vtable.add(slot * 8L);
      long target = getLong(at);
      if (target == 0) {
        continue;
      }
      Address entry = toAddr(target);
      Function f = function_at(entry);
      long size = f == null ? 0 : f.getBody().getNumAddresses();
      println(String.format("slot %2d +0x%03x -> %s  body %d", slot, slot * 8, entry, size));
      if (f == null) {
        println("   (no function: nothing to decompile)");
        continue;
      }
      if (size < minBody) { /* (a name or attribute getter: one line of C, nothing about the stage) */
        println("   (small body: skipped)");
        continue;
      }
      DecompInterface decompiler = new DecompInterface();
      try {
        decompiler.openProgram(currentProgram);
        DecompileResults result = decompiler.decompileFunction(f, 60, monitor);
        if (result != null && result.decompileCompleted() && result.getDecompiledFunction() != null) {
          println(result.getDecompiledFunction().getC());
        } else {
          println("   (decompile failed)");
        }
      } finally {
        decompiler.dispose();
      }
    }
    if (out != null) {
      out.close();
    }
  }

  private PrintWriter out;

  /** A line to both the console and the file. */
  @Override
  public void println(String line) {
    super.println(line);
    if (out != null) {
      out.println(line);
      out.flush();
    }
  }

  /** The function at an address, made first if nothing has disassembled it yet. */
  private Function function_at(Address entry) throws Exception {
    Function f = getFunctionAt(entry);
    if (f != null) {
      return f;
    }
    DisassembleCommand disassemble = new DisassembleCommand(entry, null, true);
    disassemble.applyTo(currentProgram, monitor);
    CreateFunctionCmd create = new CreateFunctionCmd(entry);
    create.applyTo(currentProgram, monitor);
    f = getFunctionAt(entry);
    if (f != null) {
      // A function found through the vtable starts as a plain pointer: give the body a first pass of the listing's
      // own flow so the decompiler sees calls and branches, not one instruction.
      Instruction first = getInstructionAt(entry);
      if (first != null && f.getBody().getNumAddresses() < 2) {
        println("   (a stub: " + first + ")");
      }
    }
    return f;
  }
}
