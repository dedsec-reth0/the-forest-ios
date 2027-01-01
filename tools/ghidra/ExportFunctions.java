// Ghidra script: writes the function list the recompiler reads (third_party/x86recomp/tools/recomp.py,
// load_functions): a header line, then "address,size,thunk" per function (hex address, number of addresses in the
// body, true/false). Headless: analyzeHeadless <proj dir> <name> -import <image> -postScript ExportFunctions.java <out.csv>
//@category mafia2re
import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.Function;

import java.io.PrintWriter;

public class ExportFunctions extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        String out = args.length > 0 ? args[0] : askString("ExportFunctions", "Output CSV");
        int n = 0;
        try (PrintWriter w = new PrintWriter(out)) {
            w.println("address,size,thunk");
            for (Function f : currentProgram.getFunctionManager().getFunctions(true)) {
                if (f.isExternal()) continue;
                w.printf("%08x,%d,%s%n", f.getEntryPoint().getOffset(), f.getBody().getNumAddresses(),
                         f.isThunk() ? "true" : "false");
                ++n;
            }
        }
        println("ExportFunctions: " + n + " functions -> " + out);
    }
}
