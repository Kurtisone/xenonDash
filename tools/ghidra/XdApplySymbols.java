// Applique au programme courant les entrées produites par tools/ghidra/xd_ghidra.py (fonctions, imports, étiquettes,
// commentaires). Arguments : <entrees.tsv>. Lignes : genre, adresse (hex), nom, taille, commentaire, séparés par des
// tabulations ; genre field = champ de la structure D3DDevice (décalage, nom, type:nombre, commentaire), proto = prototype
// (adresse, type de retour, paramètres nom:type:registre), dev = fonction qui reçoit le périphérique (adresse, registre).
// Image : sect = section (adresse, nom, taille, droits), str = chaîne citée (w UTF-16, c octets ; taille), ptr = pointeur
// rangé dans les données, ref = référence d'une instruction vers une donnée, arg = paramètre qui reçoit des chaînes
// (fonction, numéro du registre, w ou c, nombre d'arguments habituel).
// Classes C++ (xd_classes.py) : class = structure (vtable, nom, taille), member = membre (décalage, classe, nom), slot =
// méthode virtuelle (rang, classe, fonction), this = fonction dont r3 est l'objet (adresse, classe).
// Les instructions vectorielles du Xenon inconnues de Ghidra, sont remplacées par des nop (commentaire à leur adresse).
// Genre fn = début de fonction (corps calculé par Ghidra en suivant le flot), inl = idem marquée « inline »
// (aides de sauvegarde des registres), imp = thunk d'import (corps de <taille> octets), lbl = étiquette de donnée.
// Réapplicable : les noms existants sont remplacés, rien n'est supprimé.
//@category XenonDash

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.List;

import ghidra.app.cmd.disassemble.DisassembleCommand;
import ghidra.app.cmd.function.CreateFunctionCmd;
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.address.AddressSet;
import ghidra.program.model.address.AddressSpace;
import ghidra.program.model.data.ArrayDataType;
import ghidra.program.model.data.CategoryPath;
import ghidra.program.model.data.CharDataType;
import ghidra.program.model.data.UnsignedLongLongDataType;
import ghidra.program.model.data.WideChar16DataType;
import ghidra.program.model.listing.Function.FunctionUpdateType;
import ghidra.program.model.listing.ParameterImpl;
import ghidra.program.model.listing.Variable;
import ghidra.program.model.data.DataType;
import ghidra.program.model.data.DataTypeConflictHandler;
import ghidra.program.model.data.DoubleDataType;
import ghidra.program.model.data.FloatDataType;
import ghidra.program.model.data.PointerDataType;
import ghidra.program.model.data.StructureDataType;
import ghidra.program.model.data.TerminatedStringDataType;
import ghidra.program.model.data.TerminatedUnicodeDataType;
import ghidra.program.model.listing.CodeUnit;
import ghidra.program.model.mem.Memory;
import ghidra.program.model.mem.MemoryBlock;
import ghidra.program.model.symbol.RefType;
import ghidra.program.model.data.UnsignedIntegerDataType;
import ghidra.program.model.data.VoidDataType;
import ghidra.program.model.lang.Register;
import ghidra.program.model.listing.FlowOverride;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.FunctionManager;
import ghidra.program.model.listing.Instruction;
import ghidra.program.model.listing.InstructionIterator;
import ghidra.program.model.listing.Listing;
import ghidra.program.model.listing.Bookmark;
import ghidra.program.model.listing.Parameter;
import ghidra.program.model.listing.ParameterImpl;
import ghidra.program.model.listing.ReturnParameterImpl;
import ghidra.program.model.listing.Variable;
import ghidra.program.model.listing.VariableStorage;
import ghidra.program.model.pcode.HighFunction;
import ghidra.program.model.pcode.HighFunctionDBUtil;
import ghidra.program.model.symbol.FlowType;
import ghidra.program.model.symbol.SourceType;
import ghidra.program.model.symbol.Symbol;
import ghidra.program.model.symbol.SymbolTable;

public class XdApplySymbols extends GhidraScript {

	private static boolean isCode(String kind) {
		return kind.equals("fn") || kind.equals("inl") || kind.equals("imp");
	}

	// Vectoriel du Xenon inconnu de Ghidra. VMX128 : opcodes primaires 5 et 6 en entier ; dans l'opcode 4, partagé avec
	// Altivec, les formes que celui-ci n'a pas (bit 0x10 : vsldoi128 ; bits 0x23 = 3 : chargements et rangements, les bits
	// 0xC portant le numéro de registre). Opcode 31 : les accès non alignés lvlx, lvrx, stvlx, stvrx (et leurs formes l).
	private static boolean isXenonVector(int w) {
		int op = w >>> 26;
		if (op == 31) {
			int xo = (w >>> 1) & 0x3FF;
			return xo == 519 || xo == 551 || xo == 647 || xo == 679 || xo == 775 || xo == 807 || xo == 903 || xo == 935;
		}
		return op == 5 || op == 6 || (op == 4 && ((w & 0x10) != 0 || (w & 0x23) == 0x03));
	}

	/** Remplace une instruction vectorielle par un nop, ainsi que celles qui la suivent (un calcul vectoriel en enchaîne des dizaines). */
	private int patchVector(Address a, AddressSet again) throws Exception {
		int n = 0;
		again.add(a);
		while (currentProgram.getMemory().contains(a) && isXenonVector(currentProgram.getMemory().getInt(a))) {
			int w = currentProgram.getMemory().getInt(a);
			currentProgram.getListing().clearCodeUnits(a, a.add(3), false);
			currentProgram.getMemory().setInt(a, 0x60000000);
			setPreComment(a, String.format("VMX %08x", w));
			a = a.add(4);
			n++;
		}
		return n;
	}

	/** Neutralise les instructions vectorielles atteintes par le désassemblage et le reprend, jusqu'à la fin. */
	private void neutralizeVector() throws Exception {
		// Une forme que le processeur de Ghidra décoderait de travers : un seul parcours de tout le programme.
		List<Address> found = new ArrayList<>();
		InstructionIterator it = currentProgram.getListing().getInstructions(true);
		while (it.hasNext()) {
			Instruction ins = it.next();
			if (ins.getLength() == 4 && isXenonVector(currentProgram.getMemory().getInt(ins.getAddress()))) {
				found.add(ins.getAddress());
			}
		}
		// Puis les refus (signet « Error ») : chaque reprise du désassemblage peut en découvrir d'autres.
		int total = 0, unknown = 0;
		while (true) {
			monitor.checkCancelled();
			List<Bookmark> bad = new ArrayList<>();
			currentProgram.getBookmarkManager().getBookmarksIterator("Error").forEachRemaining(bad::add);
			unknown = 0;
			for (Bookmark b : bad) {
				Address a = b.getAddress();
				if (currentProgram.getMemory().contains(a) && a.getOffset() % 4 == 0 &&
					isXenonVector(currentProgram.getMemory().getInt(a))) {
					found.add(a);
					currentProgram.getBookmarkManager().removeBookmark(b);
				}
				else {
					unknown++;
				}
			}
			if (found.isEmpty()) {
				break;
			}
			AddressSet again = new AddressSet();
			for (Address a : found) {
				total += patchVector(a, again);
			}
			found.clear();
			new DisassembleCommand(again, null, true).applyTo(currentProgram, monitor);
		}
		println("instructions vectorielles remplacées par des nop : " + total + " ; autres refus du désassemblage : " + unknown);
	}

	/** Un bloc par section, avec ses droits : les valeurs de .rdata, en lecture seule, apparaissent dans le C. */
	private void applySections(List<String[]> rows) throws Exception {
		Memory memory = currentProgram.getMemory();
		for (String[] r : rows) {
			if (!r[0].equals("sect")) {
				continue;
			}
			Address a = currentProgram.getAddressFactory().getDefaultAddressSpace().getAddress(Long.parseLong(r[1], 16));
			MemoryBlock block = memory.getBlock(a);
			if (block == null) {
				continue;
			}
			if (!block.getStart().equals(a)) {
				memory.split(block, a);
				block = memory.getBlock(a);
			}
			try {
				block.setName(r[2]);
			}
			catch (Exception e) {
				printerr("section " + r[2] + " : " + e.getMessage());
			}
			block.setRead(true);
			block.setWrite(r[4].equals("rw"));
			block.setExecute(r[4].equals("rx"));
		}
	}

	/** Chaînes citées, pointeurs des données et références du code : ce que l'auto-analyse aurait posé. */
	private void applyData(List<String[]> rows) throws Exception {
		AddressSpace sp = currentProgram.getAddressFactory().getDefaultAddressSpace();
		DataType pointer = new PointerDataType(null, 4, currentProgram.getDataTypeManager());
		int strings = 0, pointers = 0, refs = 0, skipped = 0;
		for (String[] r : rows) {
			boolean str = r[0].equals("str");
			if (!str && !r[0].equals("ptr") && !r[0].equals("ref")) {
				continue;
			}
			monitor.checkCancelled();
			Address a = sp.getAddress(Long.parseLong(r[1], 16));
			if (r[0].equals("ref")) {
				currentProgram.getReferenceManager().addMemoryReference(a, sp.getAddress(Long.parseLong(r[2], 16)),
					RefType.DATA, SourceType.IMPORTED, CodeUnit.MNEMONIC);
				refs++;
				continue;
			}
			try {
				createData(a, !str ? pointer : r[2].equals("w") ? TerminatedUnicodeDataType.dataType
						: TerminatedStringDataType.dataType);
				if (str) {
					strings++;
				}
				else {
					pointers++;
				}
			}
			catch (Exception e) {
				skipped++; // déjà posée, ou recouvre une autre donnée
			}
		}
		println(String.format("image : %d chaînes, %d pointeurs, %d références, %d déjà couvertes", strings, pointers,
			refs, skipped));
	}

	/** Structures des classes : la vtable (un champ par méthode, au nom de la fonction) et les membres nommés. */
	private void applyClasses(List<String[]> rows) throws Exception {
		Map<String, StructureDataType> classes = new LinkedHashMap<>();
		Map<String, StructureDataType> tables = new LinkedHashMap<>();
		AddressSpace sp = currentProgram.getAddressFactory().getDefaultAddressSpace();
		var types = currentProgram.getDataTypeManager();
		CategoryPath path = new CategoryPath("/XenonDash/classes");
		for (String[] r : rows) {
			if (r[0].equals("class")) {
				classes.put(r[2], new StructureDataType(path, r[2], Integer.parseInt(r[3])));
			}
			else if (r[0].equals("slot")) {
				StructureDataType t = tables.computeIfAbsent(r[2], n -> new StructureDataType(path, n + "_vtbl_t", 0));
				Function f = currentProgram.getListing().getFunctionAt(sp.getAddress(Long.parseLong(r[3], 16)));
				String name = f == null ? "m" + r[1] : f.getName();
				for (var c : t.getDefinedComponents()) {
					if (name.equals(c.getFieldName())) {
						name = name + "_" + r[1];
						break;
					}
				}
				t.add(new PointerDataType(null, 4, types), 4, name, "");
			}
		}
		if (classes.isEmpty()) {
			return;
		}
		Map<String, DataType> pointers = new LinkedHashMap<>();
		for (var e : classes.entrySet()) {
			StructureDataType s = e.getValue();
			StructureDataType t = tables.get(e.getKey());
			if (t != null && s.getLength() >= 4) {
				DataType table = types.addDataType(t, DataTypeConflictHandler.REPLACE_HANDLER);
				s.replaceAtOffset(0, new PointerDataType(table, 4, types), 4, "vtbl", "");
			}
		}
		for (String[] r : rows) {
			if (r[0].equals("member")) {
				StructureDataType s = classes.get(r[2]);
				int offset = Integer.parseInt(r[1], 16);
				if (s != null && offset + 4 <= s.getLength()) {
					s.replaceAtOffset(offset, UnsignedIntegerDataType.dataType, 4, r[3], r.length > 4 ? r[4] : "");
				}
			}
		}
		for (var e : classes.entrySet()) {
			DataType s = types.addDataType(e.getValue(), DataTypeConflictHandler.REPLACE_HANDLER);
			pointers.put(e.getKey(), new PointerDataType(s, 4, types));
		}
		Map<Long, DataType> objects = new LinkedHashMap<>();
		for (String[] r : rows) {
			if (r[0].equals("this") && pointers.containsKey(r[2])) {
				objects.put(Long.parseLong(r[1], 16), pointers.get(r[2]));
			}
		}
		println("classes : " + classes.size() + " structures, " + typeArguments(objects, "r3", "self") +
			" fonctions typées");
	}

	/** Paramètres qui reçoivent des chaînes : typés pointeurs, le décompilateur écrit alors le texte à l'appel. */
	private void applyArguments(List<String[]> rows) throws Exception {
		AddressSpace sp = currentProgram.getAddressFactory().getDefaultAddressSpace();
		var types = currentProgram.getDataTypeManager();
		DataType wide = new PointerDataType(new WideChar16DataType(types), 4, types);
		DataType narrow = new PointerDataType(CharDataType.dataType, 4, types);
		Map<Long, Map<Integer, DataType>> found = new LinkedHashMap<>();
		Map<Long, Boolean> stubs = new LinkedHashMap<>();
		Map<Long, Integer> counts = new LinkedHashMap<>();
		for (String[] r : rows) {
			if (r[0].equals("arg")) {
				long at = Long.parseLong(r[1], 16);
				found.computeIfAbsent(at, k -> new LinkedHashMap<>())
					.put(Integer.parseInt(r[2]), r[3].equals("w") ? wide : narrow);
				counts.put(at, Integer.parseInt(r[4]));
			}
			else if (r[0].equals("imp")) {
				stubs.put(Long.parseLong(r[1], 16), true);
			}
		}
		// Un thunk d'import n'a pas de corps d'où tirer ses paramètres : autant que les sites d'appel en remplissent ; la
		// famille printf est variadique.
		int imports = 0;
		Map<Integer, Map<Long, DataType>> others = new LinkedHashMap<>();
		for (var e : found.entrySet()) {
			monitor.checkCancelled();
			Function f = currentProgram.getListing().getFunctionAt(sp.getAddress(e.getKey()));
			if (f == null) {
				continue;
			}
			if (!stubs.containsKey(e.getKey())) {
				for (var a : e.getValue().entrySet()) {
					others.computeIfAbsent(a.getKey(), k -> new LinkedHashMap<>()).put(e.getKey(), a.getValue());
				}
				continue;
			}
			List<Variable> params = new ArrayList<>();
			boolean variadic = f.getName().contains("printf");
			int last = Collections.max(e.getValue().keySet());
			if (!variadic) {
				last = Math.max(last, 2 + counts.get(e.getKey()));
			}
			for (int reg = 3; reg <= last; reg++) {
				DataType t = e.getValue().getOrDefault(reg, UnsignedLongLongDataType.dataType);
				params.add(new ParameterImpl("a" + (reg - 2), t, currentProgram));
			}
			f.replaceParameters(params, FunctionUpdateType.DYNAMIC_STORAGE_ALL_PARAMS, true, SourceType.IMPORTED);
			f.setVarArgs(variadic);
			imports++;
		}
		int typed = 0;
		for (var e : others.entrySet()) {
			for (var a : e.getValue().entrySet()) {
				typed += typeArguments(Map.of(a.getKey(), a.getValue()), "r" + e.getKey(), "str" + e.getKey());
			}
		}
		println("chaînes en argument : " + imports + " imports, " + typed + " paramètres de fonctions");
	}

	/** Donne à l'argument porté par `register` de chaque fonction le type et le nom voulus ; rend le nombre typé. */
	private int typeArguments(Map<Long, DataType> functions, String register, String name) throws Exception {
		AddressSpace sp = currentProgram.getAddressFactory().getDefaultAddressSpace();
		DecompInterface di = new DecompInterface();
		int typed = 0, failed = 0;
		if (!di.openProgram(currentProgram)) {
			printerr("décompilateur indisponible : " + di.getLastMessage());
			return 0;
		}
		try {
			for (var e : functions.entrySet()) {
				monitor.checkCancelled();
				Function f = currentProgram.getListing().getFunctionAt(sp.getAddress(e.getKey()));
				if (f == null) {
					continue;
				}
				try {
					HighFunction high = di.decompileFunction(f, 60, monitor).getHighFunction();
					if (high == null) {
						continue;
					}
					HighFunctionDBUtil.commitParamsToDatabase(high, true, HighFunctionDBUtil.ReturnCommitOption.COMMIT,
						SourceType.ANALYSIS);
					for (Parameter p : f.getParameters()) {
						if (p.getRegister() != null && register.equals(p.getRegister().getBaseRegister().getName())) {
							p.setDataType(e.getValue(), SourceType.USER_DEFINED);
							p.setName(name, SourceType.USER_DEFINED);
							typed++;
							break;
						}
					}
				}
				catch (Exception x) {
					if (++failed <= 10) {
						printerr(f.getName() + " : " + x);
					}
				}
			}
		}
		finally {
			di.dispose();
		}
		return typed;
	}

	private DataType type(String name, DataType device) {
		switch (name) {
			case "D3DDevice*":
				return new PointerDataType(device, currentProgram.getDataTypeManager());
			case "void*":
				return new PointerDataType(VoidDataType.dataType, currentProgram.getDataTypeManager());
			case "f32":
				return FloatDataType.dataType;
			case "f64":
				return DoubleDataType.dataType;
			case "void":
				return VoidDataType.dataType;
			default:
				return UnsignedIntegerDataType.dataType;
		}
	}

	/** Stockage dans un registre : les valeurs plus étroites occupent ses octets de poids faible (gros-boutiste). */
	private VariableStorage storage(String register, DataType t) throws Exception {
		Register r = currentProgram.getRegister(register);
		return new VariableStorage(currentProgram, r.getAddress().add(r.getMinimumByteSize() - t.getLength()), t.getLength());
	}

	private DataType deviceType(List<String[]> rows) {
		int size = 0x4000;
		for (String[] r : rows) {
			if (r[0].equals("field")) {
				String[] t = r[3].split(":");
				size = Math.max(size, Integer.parseInt(r[1], 16) + 4 * Integer.parseInt(t[1]));
			}
		}
		StructureDataType s = new StructureDataType(new CategoryPath("/XenonDash"), "D3DDevice", size);
		for (String[] r : rows) {
			if (!r[0].equals("field")) {
				continue;
			}
			String[] t = r[3].split(":");
			int count = Integer.parseInt(t[1]);
			DataType dt = type(t[0], null);
			if (count > 1) {
				dt = new ArrayDataType(dt, count, 4);
			}
			s.replaceAtOffset(Integer.parseInt(r[1], 16), dt, 4 * count, r[2], r.length > 4 ? r[4] : "");
		}
		return currentProgram.getDataTypeManager().addDataType(s, DataTypeConflictHandler.REPLACE_HANDLER);
	}

	/** Types du périphérique : structure, prototypes des rôles, argument qui le porte dans les autres fonctions qui l'utilisent. */
	private void applyDevice(List<String[]> rows) throws Exception {
		if (rows.stream().noneMatch(r -> r[0].equals("field"))) {
			return;
		}
		DataType device = deviceType(rows);
		AddressSpace sp = currentProgram.getAddressFactory().getDefaultAddressSpace();
		Listing listing = currentProgram.getListing();
		DecompInterface di = new DecompInterface();
		int protos = 0, devices = 0, failed = 0;
		if (!di.openProgram(currentProgram)) {
			printerr("décompilateur indisponible : " + di.getLastMessage());
			return;
		}
		try {
			for (String[] r : rows) {
				monitor.checkCancelled();
				boolean proto = r[0].equals("proto");
				if (!proto && !r[0].equals("dev")) {
					continue;
				}
				Function f = listing.getFunctionAt(sp.getAddress(Long.parseLong(r[1], 16)));
				if (f == null) {
					continue;
				}
				try {
					if (proto) {
						DataType ret = type(r[2], device);
						Variable result = new ReturnParameterImpl(ret, r[2].equals("void") ? VariableStorage.VOID_STORAGE
								: storage("r3", ret), currentProgram);
						List<Variable> params = new ArrayList<>();
						for (String p : r[3].split(",")) {
							String[] q = p.split(":");
							DataType t = type(q[1], device);
							params.add(new ParameterImpl(q[0], t, storage(q[2], t), currentProgram));
						}
						f.updateFunction(currentProgram.getCompilerSpec().getDefaultCallingConvention().getName(), result, params, Function.FunctionUpdateType.CUSTOM_STORAGE, true,
							SourceType.USER_DEFINED);
						protos++;
					}
					else {
						DecompileResults d = di.decompileFunction(f, 60, monitor);
						HighFunction high = d.getHighFunction();
						if (high == null) {
							continue;
						}
						HighFunctionDBUtil.commitParamsToDatabase(high, true, HighFunctionDBUtil.ReturnCommitOption.COMMIT,
							SourceType.ANALYSIS);
						for (Parameter p : f.getParameters()) {
							if (p.getRegister() != null && r[2].equals(p.getRegister().getBaseRegister().getName())) {
								p.setDataType(type("D3DDevice*", device), SourceType.USER_DEFINED);
								p.setName("dev", SourceType.USER_DEFINED);
								devices++;
								break;
							}
						}
					}
				}
				catch (Exception e) {
					if (++failed <= 10) {
						printerr(f.getName() + " : " + e);
					}
				}
			}
		}
		finally {
			di.dispose();
		}
		println(String.format("périphérique : %d prototypes, %d fonctions typées, échecs %d", protos, devices, failed));
	}

	@Override
	protected void run() throws Exception {
		String[] args = getScriptArgs();
		if (args.length < 1) {
			printerr("usage : XdApplySymbols.java <entrees.tsv>");
			return;
		}
		List<String[]> rows = new ArrayList<>();
		for (String line : Files.readAllLines(Paths.get(args[0]), StandardCharsets.UTF_8)) {
			if (line.isEmpty() || line.startsWith("#")) {
				continue;
			}
			String[] r = line.split("\t", -1);
			if (r.length >= 3) {
				rows.add(r);
			}
		}
		AddressSpace sp = currentProgram.getAddressFactory().getDefaultAddressSpace();
		Listing listing = currentProgram.getListing();
		SymbolTable st = currentProgram.getSymbolTable();

		applySections(rows);

		// 1) Désassemblage depuis tous les débuts de code connus (en une commande : bien plus rapide qu'adresse par adresse).
		AddressSet starts = new AddressSet();
		for (String[] r : rows) {
			if (isCode(r[0])) {
				starts.add(sp.getAddress(Long.parseLong(r[1], 16)));
			}
		}
		monitor.setMessage("désassemblage de " + starts.getNumAddresses() + " débuts");
		new DisassembleCommand(starts, null, true).applyTo(currentProgram, monitor);
		neutralizeVector();

		// 2) Création des fonctions (toutes d'abord : une création peut toucher le nom d'une autre, voir 3).
		int failed = 0;
		monitor.initialize(rows.size());
		for (String[] r : rows) {
			monitor.checkCancelled();
			monitor.incrementProgress(1);
			if (!isCode(r[0])) {
				continue;
			}
			Address a = sp.getAddress(Long.parseLong(r[1], 16));
			if (listing.getFunctionAt(a) != null) {
				CreateFunctionCmd.fixupFunctionBody(currentProgram, listing.getFunctionAt(a), monitor);
				continue;
			}
			long size = r.length > 3 && !r[3].isEmpty() ? Long.parseLong(r[3]) : 0;
			AddressSet body = r[0].equals("imp") && size > 0 ? new AddressSet(a, a.add(size - 1)) : null;
			CreateFunctionCmd cmd = new CreateFunctionCmd(r[2], a, body, SourceType.IMPORTED);
			if (!cmd.applyTo(currentProgram, monitor) && ++failed <= 20) {
				printerr("fonction non créée à " + a + " (" + r[2] + ") : " + cmd.getStatusMsg());
			}
		}

		// 3) Noms, « inline », étiquettes, commentaires. Une fonction réduite à un saut devient un « thunk » pour Ghidra,
		// qui affiche alors le nom de sa cible (XGetAVPack, saut vers HalGetCurrentAVPack, s'affichait HalGetCurrentAVPack) :
		// elle redevient une fonction ordinaire avec son propre nom.
		int nf = 0, ni = 0, nl = 0, nc = 0, renamed = 0, unthunked = 0;
		for (String[] r : rows) {
			monitor.checkCancelled();
			Address a = sp.getAddress(Long.parseLong(r[1], 16));
			String kind = r[0];
			String name = r[2];
			String comment = r.length > 4 ? r[4] : "";
			if (!isCode(kind) && !kind.equals("lbl")) {
				continue; // les autres genres ont leur passe
			}
			try {
				if (isCode(kind)) {
					Function f = listing.getFunctionAt(a);
					if (f == null) {
						continue;
					}
					if (f.isThunk()) {
						f.setThunkedFunction(null);
						unthunked++;
					}
					if (!f.getName().equals(name)) {
						f.setName(name, SourceType.IMPORTED);
						renamed++;
					}
					f.setInline(kind.equals("inl"));
					if (kind.equals("imp")) {
						ni++;
					}
					else {
						nf++;
					}
				}
				else if (kind.equals("lbl")) {
					Symbol s = st.createLabel(a, name, SourceType.IMPORTED);
					s.setPrimary();
					nl++;
				}
				if (!comment.isEmpty()) {
					setPlateComment(a, comment);
					nc++;
				}
			}
			catch (Exception e) {
				if (++failed <= 20) {
					printerr(a + " (" + name + ") : " + e.getMessage());
				}
			}
		}
		// 4) Appels terminaux : « b fonction » devient CALL_RETURN (travail de l'analyseur « Shared Return Calls », qui ne
		// tourne pas ici). Sans cela le décompilateur perd l'appel : XGetAVPack se lisait « return; ».
		int tail = 0;
		FunctionManager fm = currentProgram.getFunctionManager();
		InstructionIterator it = listing.getInstructions(true);
		while (it.hasNext()) {
			monitor.checkCancelled();
			Instruction ins = it.next();
			FlowType ft = ins.getFlowType();
			if (!ft.isJump() || ft.isConditional() || ft.isComputed() || ft.isCall() ||
				ins.getFlowOverride() != FlowOverride.NONE) {
				continue;
			}
			Address[] flows = ins.getFlows();
			if (flows.length != 1 || fm.getFunctionAt(flows[0]) == null) {
				continue;
			}
			Function self = fm.getFunctionContaining(ins.getAddress());
			if (self != null && self.getEntryPoint().equals(flows[0])) {
				continue; // boucle vers sa propre entrée
			}
			ins.setFlowOverride(FlowOverride.CALL_RETURN);
			tail++;
		}
		applyData(rows);
		applyArguments(rows);
		applyDevice(rows);
		applyClasses(rows);
		println(String.format("fonctions %d, imports %d, étiquettes %d, commentaires %d, renommées %d, " +
			"thunks rendus ordinaires %d, appels terminaux %d, échecs %d",
			nf, ni, nl, nc, renamed, unthunked, tail, failed));
	}
}
