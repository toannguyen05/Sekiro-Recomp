// Ghidra headless pre-script: the analyzers worth their time on sekiro.exe (about 70 MB, 237k functions). RTTI (class
// names of vtables), .pdata function starts, references and strings stay on; the decompiler-driven passes, which run
// the decompiler over every function, are turned off (they took most of the time; DecompileAt.java decompiles the
// functions that matter on demand).
//   analyzeHeadless <dir> <project> -import <exe> -scriptPath ios/tools/ghidra -preScript ConfigureAnalysis.java
//@category Sekiro
import ghidra.app.script.GhidraScript;

public class ConfigureAnalysis extends GhidraScript {
    private void off(String name) {
        try { setAnalysisOption(currentProgram, name, "false"); println("analyzer off: " + name); }
        catch (Exception e) { println("analyzer not found: " + name); }
    }
    @Override
    public void run() throws Exception {
        off("Create Address Tables");   // AddressTableAnalyzer: ran out of heap on sekiro.exe (2 GB in REA, 8-10 GB standalone)
        off("Decompiler Parameter ID");
        off("Decompiler Switch Analysis");
        off("Call Convention ID");
        off("Stack");
        off("Aggressive Instruction Finder");
        off("Condense Filler Bytes");
    }
}
