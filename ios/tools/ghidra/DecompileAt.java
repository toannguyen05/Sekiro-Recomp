// Ghidra headless script: decompiles the functions at the given addresses (and lists their callers and callees),
// for checking what a hot function in the profiler's [sample] lines does in the original executable.
//   analyzeHeadless <project dir> <project> -process <program> -noanalysis -scriptPath ios/tools/ghidra \
//     -postScript DecompileAt.java <address file> <output file>
// The address file has one hex address per line (F_14267abd0, 0x14267abd0 or 14267abd0; '#' starts a comment).
// A function missing from the program (imported with -noanalysis) is disassembled and created first.
// The output holds decompiled game code: write it under ios/build/, never into the repository.
//@category Sekiro
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileOptions;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.cmd.disassemble.DisassembleCommand;
import ghidra.app.cmd.function.CreateFunctionCmd;
import ghidra.program.model.address.Address;
import ghidra.program.model.address.AddressSet;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.Instruction;
import ghidra.program.model.symbol.Reference;
import java.io.PrintWriter;
import java.nio.file.Files;
import java.nio.file.Paths;
import java.util.List;
import java.util.Set;
import java.util.TreeSet;

public class DecompileAt extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        if (args.length < 2) { printerr("usage: DecompileAt.java <address file> <output file>"); return; }
        List<String> lines = Files.readAllLines(Paths.get(args[0]));
        DecompInterface dec = new DecompInterface();
        DecompileOptions opt = new DecompileOptions();
        dec.setOptions(opt);
        dec.openProgram(currentProgram);
        try (PrintWriter out = new PrintWriter(Files.newBufferedWriter(Paths.get(args[1])))) {
            for (String line : lines) {
                String s = line.split("#")[0].trim();
                if (s.isEmpty()) continue;
                s = s.replaceFirst("^F_", "").replaceFirst("^0x", "");
                Address a = toAddr(Long.parseUnsignedLong(s, 16));
                Function f = getFunctionContaining(a);
                if (f == null) {
                    new DisassembleCommand(a, null, true).applyTo(currentProgram, monitor);
                    new CreateFunctionCmd(a).applyTo(currentProgram, monitor);
                    f = getFunctionAt(a);
                }
                out.println("==== " + a + (f == null ? " (no function)" : " " + f.getName() + " entry " + f.getEntryPoint()
                    + ", " + f.getBody().getNumAddresses() + " bytes"));
                if (f == null) continue;
                // callees: the direct call targets in the body; callers: references to the entry
                Set<String> callees = new TreeSet<>(), callers = new TreeSet<>();
                for (Instruction i : currentProgram.getListing().getInstructions(f.getBody(), true))
                    if (i.getFlowType().isCall())
                        for (Address t : i.getFlows()) callees.add(t.toString());
                for (Reference r : getReferencesTo(f.getEntryPoint())) {
                    Function cf = getFunctionContaining(r.getFromAddress());
                    callers.add(r.getFromAddress() + (cf != null ? " in " + cf.getEntryPoint() : "") + " (" + r.getReferenceType() + ")");
                }
                out.println("calls: " + callees);
                out.println("called from: " + callers);
                DecompileResults r = dec.decompileFunction(f, 120, monitor);
                out.println(r.decompileCompleted() ? r.getDecompiledFunction().getC() : "decompile failed: " + r.getErrorMessage());
                out.flush();
            }
        }
        dec.dispose();
    }
}
