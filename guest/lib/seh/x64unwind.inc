static ULONG64 *gpr(PCONTEXT c, ULONG reg)
{
    return &c->Rax + reg;
}

static M128A *xmm(PCONTEXT c, ULONG reg)
{
    return &c->Xmm0 + reg;
}

static ULONG code_slots(const UNWIND_CODE *code)
{
    switch (code->UnwindOp) {
    case UWOP_ALLOC_LARGE:
        return code->OpInfo ? 3 : 2;
    case UWOP_SAVE_NONVOL:
    case UWOP_SAVE_XMM128:
        return 2;
    case UWOP_SAVE_NONVOL_FAR:
    case UWOP_SPARE_CODE:
    case UWOP_SAVE_XMM128_FAR:
        return 3;
    case UWOP_EPILOG:
    default:
        return 1;
    }
}

static BOOLEAN is_canonical_addr(ULONG64 addr)
{
  return (ULONG64)((LONG64)(addr << 16) >> 16) == addr;
}

/* the includer may say whether a page is mapped, and whether a value is a code address. */
#ifndef SEH_PAGE_MAPPED
#define SEH_PAGE_MAPPED(p) 1
#endif
#ifndef SEH_CODE_ADDRESS
#define SEH_CODE_ADDRESS(a) 1
#endif

static BOOLEAN unwind_mem_ok(ULONG64 addr, ULONG64 size)
{
  if (!size || addr > ~0ull - size)
    return FALSE;
  ULONG64 start = addr & ~0xFFFull;
  ULONG64 end = (addr + size - 1) & ~0xFFFull;
  for (ULONG64 p = start;; p += 0x1000) {
    if (!SEH_PAGE_MAPPED(p))
      return FALSE;
    if (p == end)
      break;
  }
  return TRUE;
}

static BOOLEAN unwind_stack_ok(ULONG64 addr, ULONG64 size, ULONG64 low,
                               ULONG64 high)
{
  if (!size || addr > ~0ull - size)
    return FALSE;
  if (low < high)
    return addr >= low && addr + size <= high;
  return unwind_mem_ok(addr, size);
}

static ULONG primary_begin(ULONG64 base, PRUNTIME_FUNCTION f)
{
  ULONG begin = f->BeginAddress;
  if (!unwind_mem_ok(base + f->UnwindData, sizeof(UNWIND_INFO)))
    return begin;
  const UNWIND_INFO *info = (const UNWIND_INFO *)(base + f->UnwindData);
  for (ULONG hops = 0; hops < 32 && (info->Flags & UNW_FLAG_CHAININFO);
       hops++) {
    ULONG idx = (info->CountOfCodes + 1u) & ~1u;
    ULONG64 chained_addr = (ULONG64)&info->UnwindCode[idx];
    if (!unwind_mem_ok(chained_addr, sizeof(RUNTIME_FUNCTION)))
      break;
    PRUNTIME_FUNCTION chained = (PRUNTIME_FUNCTION)chained_addr;
    begin = chained->BeginAddress;
    if (!unwind_mem_ok(base + chained->UnwindData, sizeof(UNWIND_INFO)))
      break;
    info = (const UNWIND_INFO *)(base + chained->UnwindData);
  }
  return begin;
}

static BOOLEAN in_epilog(ULONG64 pc, ULONG64 base, PRUNTIME_FUNCTION f,
                         const UNWIND_INFO *info)
{
  const UCHAR *p = (const UCHAR *)pc;
  if (!unwind_mem_ok((ULONG64)p, 1))
    return FALSE;
  if ((p[0] & 0xF8) == 0x48) {
    if (!unwind_mem_ok((ULONG64)p, 3))
      return FALSE;
    if (p[1] == 0x83 && p[2] == 0xC4) {
      if (!unwind_mem_ok((ULONG64)p, 4))
        return FALSE;
      p += 4;
    }
    else if (p[1] == 0x81 && p[2] == 0xC4) {
      if (!unwind_mem_ok((ULONG64)p, 7))
        return FALSE;
      p += 7;
    }
    else if (p[1] == 0x8D && (p[2] & 0x38) == 0x20) {
      UCHAR mod = p[2] >> 6;
      ULONG reg = (ULONG)((p[2] & 7) | ((p[0] & 1) << 3));
      if (info->FrameRegister == 0 || reg != info->FrameRegister)
        return FALSE;
      ULONG len = mod == 1 ? 4 : mod == 2 ? 7 : 3;
      if (!unwind_mem_ok((ULONG64)p, len))
        return FALSE;
      p += len;
    }
  }
  for (ULONG pops = 0; pops < 32; pops++) {
    if (!unwind_mem_ok((ULONG64)p, 1))
      return FALSE;
    if ((p[0] & 0xF8) == 0x58) {
      p++;
    }
    else if ((p[0] & 0xF0) == 0x40) {
      if (!unwind_mem_ok((ULONG64)p, 2))
        return FALSE;
      if ((p[1] & 0xF8) == 0x58)
        p += 2;
      else
        break;
    }
    else {
      break;
    }
  }
  if (!unwind_mem_ok((ULONG64)p, 1))
    return FALSE;
  if (p[0] == 0xF2) {
    p++;
    if (!unwind_mem_ok((ULONG64)p, 1))
      return FALSE;
  }
  if (p[0] == 0xC3)
    return TRUE;
  if (p[0] == 0xF3)
    return unwind_mem_ok((ULONG64)p, 2) && p[1] == 0xC3;
  if (p[0] == 0xC2)
    return unwind_mem_ok((ULONG64)p, 3);
  if (p[0] == 0xE9 || p[0] == 0xEB) {
    LONG rel;
    ULONG64 target;
    if (p[0] == 0xE9) {
      if (!unwind_mem_ok((ULONG64)p, 5))
        return FALSE;
      memcpy(&rel, p + 1, 4);
      target = (ULONG64)p + 5 + (LONG64)rel;
    }
    else {
      if (!unwind_mem_ok((ULONG64)p, 2))
        return FALSE;
      target = (ULONG64)p + 2 + (LONG64)(signed char)p[1];
    }
    ULONG64 rva = target - base;
    if (rva >= f->BeginAddress && rva < f->EndAddress)
      return rva == f->BeginAddress && !(info->Flags & UNW_FLAG_CHAININFO);
    ULONG64 other_base;
    PRUNTIME_FUNCTION other = RtlLookupFunctionEntry(target, &other_base,
                                                     nullptr);
    if (!other || other_base != base)
      return TRUE;
    ULONG primary = primary_begin(base, f);
    return primary_begin(base, other) != primary || rva == primary;
  }
  if (p[0] == 0xFF)
    return unwind_mem_ok((ULONG64)p, 2) && (p[1] & 0x38) == 0x20;
  if ((p[0] & 0xF0) == 0x40) {
    return unwind_mem_ok((ULONG64)p, 3) && p[1] == 0xFF &&
           (p[2] & 0x38) == 0x20;
  }
  return FALSE;
}

static BOOLEAN run_epilog(PCONTEXT c, const UNWIND_INFO *info,
                          PKNONVOLATILE_CONTEXT_POINTERS pointers,
                          ULONG64 low, ULONG64 high)
{
  const UCHAR *p = (const UCHAR *)c->Rip;
  if (!unwind_mem_ok((ULONG64)p, 1))
    return FALSE;
  if ((p[0] & 0xF8) == 0x48) {
    if (!unwind_mem_ok((ULONG64)p, 3))
      return FALSE;
    if (p[1] == 0x83 && p[2] == 0xC4) {
      if (!unwind_mem_ok((ULONG64)p, 4))
        return FALSE;
      c->Rsp += (LONG64)(signed char)p[3];
      p += 4;
    }
    else if (p[1] == 0x81 && p[2] == 0xC4) {
      if (!unwind_mem_ok((ULONG64)p, 7))
        return FALSE;
      LONG v;
      memcpy(&v, p + 3, 4);
      c->Rsp += (LONG64)v;
      p += 7;
    }
    else if (p[1] == 0x8D) {
      UCHAR mod = p[2] >> 6;
      ULONG reg = (p[2] & 7) | ((p[0] & 1) << 3);
      ULONG len = mod == 1 ? 4 : mod == 2 ? 7 : 3;
      if (!unwind_mem_ok((ULONG64)p, len))
        return FALSE;
      LONG disp = 0;
      if (mod == 1)
        disp = (signed char)p[3];
      else if (mod == 2)
        memcpy(&disp, p + 3, 4);
      c->Rsp = *gpr(c, reg) + (LONG64)disp;
      p += len;
    }
  }
  for (ULONG pops = 0; pops < 32; pops++) {
    if (!unwind_mem_ok((ULONG64)p, 1))
      return FALSE;
    ULONG reg;
    if ((p[0] & 0xF8) == 0x58) {
      reg = p[0] & 7;
      p++;
    }
    else if ((p[0] & 0xF0) == 0x40) {
      if (!unwind_mem_ok((ULONG64)p, 2))
        return FALSE;
      if ((p[1] & 0xF8) == 0x58) {
        reg = (p[1] & 7) | ((p[0] & 1) << 3);
        p += 2;
      }
      else {
        break;
      }
    }
    else {
      break;
    }
    if (!unwind_stack_ok(c->Rsp, 8, low, high))
      return FALSE;
    *gpr(c, reg) = *(ULONG64 *)c->Rsp;
    if (pointers)
      pointers->IntegerContext[reg] = (ULONG64 *)c->Rsp;
    c->Rsp += 8;
  }
  if (!unwind_stack_ok(c->Rsp, 8, low, high))
    return FALSE;
  c->Rip = *(ULONG64 *)c->Rsp;
  c->Rsp += 8;
  if (unwind_mem_ok((ULONG64)p, 1) && p[0] == 0xF2)
    p++;
  if (unwind_mem_ok((ULONG64)p, 3) && p[0] == 0xC2) {
    USHORT n;
    memcpy(&n, p + 1, 2);
    c->Rsp += n;
  }
  (void)info;
  return TRUE;
}

/* version 2 unwind info lists epilogues explicitly via leading UWOP_EPILOG descriptors instead of opcode sniffing. */
static BOOLEAN in_v2_epilog(ULONG64 pc, ULONG64 base, PRUNTIME_FUNCTION f, const UNWIND_INFO *info)
{
    if (!info->CountOfCodes || info->UnwindCode[0].UnwindOp != UWOP_EPILOG)
        return FALSE;
    ULONG epilog_size = info->UnwindCode[0].CodeOffset;
    ULONG pc_rva = (ULONG)(pc - base);
    if (info->UnwindCode[0].OpInfo & 1) {
        ULONG start = f->EndAddress - epilog_size;
        if (pc_rva >= start && pc_rva - start < epilog_size)
            return TRUE;
    }
    for (ULONG i = 1; i < info->CountOfCodes; i++) {
        const UNWIND_CODE *c = &info->UnwindCode[i];
        if (c->UnwindOp != UWOP_EPILOG)
            break;
        ULONG off = c->CodeOffset | ((ULONG)c->OpInfo << 8);
        if (!off)
            break;
        ULONG start = f->EndAddress - off;
        if (pc_rva >= start && pc_rva - start < epilog_size)
            return TRUE;
    }
    return FALSE;
}

static BOOLEAN virtual_unwind_checked(ULONG type, ULONG64 base, ULONG64 pc,
                                      PRUNTIME_FUNCTION function, PCONTEXT c,
                                      PVOID *handler_data,
                                      PULONG64 establisher_frame,
                                      PKNONVOLATILE_CONTEXT_POINTERS pointers,
                                      ULONG64 low, ULONG64 high,
                                      PEXCEPTION_ROUTINE *out_handler,
                                      BOOLEAN *out_machine_frame)
{
  if (handler_data)
    *handler_data = nullptr;
  if (out_handler)
    *out_handler = nullptr;
  if (out_machine_frame)
    *out_machine_frame = FALSE;
  if (!base || !function || !c || !establisher_frame)
    return FALSE;
  if (!unwind_mem_ok(base + function->UnwindData, sizeof(UNWIND_INFO)))
    return FALSE;
  const UNWIND_INFO *info = (const UNWIND_INFO *)(base + function->UnwindData);
  ULONG64 code_bytes = 4ull + 2ull * info->CountOfCodes;
  if (!unwind_mem_ok((ULONG64)info, code_bytes))
    return FALSE;
  ULONG64 offset = pc - base - function->BeginAddress;
  ULONG64 frame_base = 0;
  BOOLEAN have_frame = FALSE, machine_frame = FALSE;

  if (info->FrameRegister) {
    BOOLEAN set = TRUE;
    if (!(info->Flags & UNW_FLAG_CHAININFO)) {
      for (ULONG i = 0; i < info->CountOfCodes;
           i += code_slots(&info->UnwindCode[i])) {
        if (info->UnwindCode[i].UnwindOp == UWOP_SET_FPREG &&
            offset < info->UnwindCode[i].CodeOffset) {
          set = FALSE;
        }
      }
    }
    if (set) {
      frame_base = *gpr(c, info->FrameRegister) - 16ull * info->FrameOffset;
      have_frame = TRUE;
    }
  }
  *establisher_frame = have_frame ? frame_base : c->Rsp;
  ULONG64 frame = *establisher_frame;

  BOOLEAN epilog = info->Version >= 2
                       ? in_v2_epilog(pc, base, function, info)
                       : (offset >= info->SizeOfProlog &&
                          in_epilog(pc, base, function, info));
  if (epilog)
    return run_epilog(c, info, pointers, low, high);

  for (ULONG hops = 0;; hops++) {
    for (ULONG i = 0; i < info->CountOfCodes;
         i += code_slots(&info->UnwindCode[i])) {
      const UNWIND_CODE *code = &info->UnwindCode[i];
      if (offset < code->CodeOffset && offset < info->SizeOfProlog)
        continue;
      ULONG op = code->UnwindOp, opinfo = code->OpInfo;
      switch (op) {
      case UWOP_PUSH_NONVOL:
        if (!unwind_stack_ok(c->Rsp, 8, low, high))
          return FALSE;
        *gpr(c, opinfo) = *(ULONG64 *)c->Rsp;
        if (pointers)
          pointers->IntegerContext[opinfo] = (ULONG64 *)c->Rsp;
        c->Rsp += 8;
        break;
      case UWOP_ALLOC_LARGE:
        if (!opinfo) {
          if (i + 1 >= info->CountOfCodes)
            return FALSE;
          c->Rsp += 8ull * code[1].FrameOffset;
        }
        else {
          if (i + 2 >= info->CountOfCodes)
            return FALSE;
          c->Rsp += (ULONG64)code[1].FrameOffset |
                    ((ULONG64)code[2].FrameOffset << 16);
        }
        break;
      case UWOP_ALLOC_SMALL:
        c->Rsp += 8ull * opinfo + 8;
        break;
      case UWOP_SET_FPREG:
        c->Rsp = frame;
        break;
      case UWOP_SAVE_NONVOL: {
        if (i + 1 >= info->CountOfCodes)
          return FALSE;
        ULONG64 slot = frame + 8ull * code[1].FrameOffset;
        if (!unwind_stack_ok(slot, 8, low, high))
          return FALSE;
        *gpr(c, opinfo) = *(ULONG64 *)slot;
        if (pointers)
          pointers->IntegerContext[opinfo] = (ULONG64 *)slot;
        break;
      }
      case UWOP_SAVE_NONVOL_FAR: {
        if (i + 2 >= info->CountOfCodes)
          return FALSE;
        ULONG64 disp = (ULONG64)code[1].FrameOffset |
                       ((ULONG64)code[2].FrameOffset << 16);
        ULONG64 slot = frame + disp;
        if (!unwind_stack_ok(slot, 8, low, high))
          return FALSE;
        *gpr(c, opinfo) = *(ULONG64 *)slot;
        if (pointers)
          pointers->IntegerContext[opinfo] = (ULONG64 *)slot;
        break;
      }
      case UWOP_SAVE_XMM128: {
        if (i + 1 >= info->CountOfCodes)
          return FALSE;
        ULONG64 slot = frame + 16ull * code[1].FrameOffset;
        if (!unwind_stack_ok(slot, 16, low, high))
          return FALSE;
        memcpy(xmm(c, opinfo), (void *)slot, 16);
        if (pointers)
          pointers->FloatingContext[opinfo] = (M128A *)slot;
        break;
      }
      case UWOP_SAVE_XMM128_FAR: {
        if (i + 2 >= info->CountOfCodes)
          return FALSE;
        ULONG64 disp = (ULONG64)code[1].FrameOffset |
                       ((ULONG64)code[2].FrameOffset << 16);
        ULONG64 slot = frame + disp;
        if (!unwind_stack_ok(slot, 16, low, high))
          return FALSE;
        memcpy(xmm(c, opinfo), (void *)slot, 16);
        if (pointers)
          pointers->FloatingContext[opinfo] = (M128A *)slot;
        break;
      }
      case UWOP_PUSH_MACHFRAME:
        if (opinfo)
          c->Rsp += 8;
        if (!unwind_stack_ok(c->Rsp, 32, low, high))
          return FALSE;
        c->Rip = *(ULONG64 *)c->Rsp;
        c->Rsp = *(ULONG64 *)(c->Rsp + 24);
        machine_frame = TRUE;
        break;
      default:
        break;
      }
    }
    if (!(info->Flags & UNW_FLAG_CHAININFO))
      break;
    if (hops >= 32)
      return FALSE;
    ULONG idx = (info->CountOfCodes + 1u) & ~1u;
    ULONG64 chained_addr = (ULONG64)&info->UnwindCode[idx];
    if (!unwind_mem_ok(chained_addr, sizeof(RUNTIME_FUNCTION)))
      return FALSE;
    PRUNTIME_FUNCTION chained = (PRUNTIME_FUNCTION)chained_addr;
    if (!unwind_mem_ok(base + chained->UnwindData, sizeof(UNWIND_INFO)))
      return FALSE;
    info = (const UNWIND_INFO *)(base + chained->UnwindData);
    if (!unwind_mem_ok((ULONG64)info, 4ull + 2ull * info->CountOfCodes))
      return FALSE;
    frame = info->FrameRegister
                ? (*gpr(c, info->FrameRegister) - 16ull * info->FrameOffset)
                : c->Rsp;
    offset = ~0ull;
  }

  if (out_machine_frame)
    *out_machine_frame = machine_frame;

  if (!machine_frame) {
    if (!unwind_stack_ok(c->Rsp, 8, low, high))
      return FALSE;
    c->Rip = *(ULONG64 *)c->Rsp;
    c->Rsp += 8;
  }

  info = (const UNWIND_INFO *)(base + function->UnwindData);
  BOOLEAN chained_entry = FALSE;
  for (ULONG hops = 0; hops < 32 && (info->Flags & UNW_FLAG_CHAININFO);
       hops++) {
    ULONG idx = (info->CountOfCodes + 1u) & ~1u;
    PRUNTIME_FUNCTION chained = (PRUNTIME_FUNCTION)&info->UnwindCode[idx];
    info = (const UNWIND_INFO *)(base + chained->UnwindData);
    chained_entry = TRUE;
  }
  ULONG64 entry_off = pc - base - function->BeginAddress;
  if ((chained_entry || entry_off >= info->SizeOfProlog) &&
      (info->Flags & type & (UNW_FLAG_EHANDLER | UNW_FLAG_UHANDLER))) {
    ULONG idx = (info->CountOfCodes + 1u) & ~1u;
    const ULONG *handler = (const ULONG *)&info->UnwindCode[idx];
    if (unwind_mem_ok((ULONG64)handler, sizeof(ULONG)) && *handler) {
      if (handler_data)
        *handler_data = (PVOID)(handler + 1);
      if (out_handler)
        *out_handler = (PEXCEPTION_ROUTINE)(base + *handler);
    }
  }
  return TRUE;
}

SEH_EXPORT PEXCEPTION_ROUTINE NTAPI RtlVirtualUnwind(
    ULONG type, ULONG64 base, ULONG64 pc, PRUNTIME_FUNCTION function,
    PCONTEXT c, PVOID *handler_data, PULONG64 establisher_frame,
    PKNONVOLATILE_CONTEXT_POINTERS pointers)
{
  PEXCEPTION_ROUTINE handler = nullptr;
  virtual_unwind_checked(type, base, pc, function, c, handler_data,
                         establisher_frame, pointers, 0, 0, &handler, nullptr);
  return handler;
}

#ifdef SEH_KERNEL
BOOLEAN KiVirtualUnwindBounded(ULONG type, ULONG64 base, ULONG64 pc,
                               PVOID function, PCONTEXT c, PVOID *handler_data,
                               PULONG64 establisher_frame, ULONG64 low,
                               ULONG64 high)
{
  return virtual_unwind_checked(type, base, pc, function, c, handler_data,
                                establisher_frame, nullptr, low, high,
                                nullptr, nullptr);
}
#endif

static PEXCEPTION_ROUTINE unwind_frame(ULONG type, PCONTEXT c,
                                       PDISPATCHER_CONTEXT dc, ULONG64 low,
                                       ULONG64 high, BOOLEAN *ok,
                                       BOOLEAN *machine_frame)
{
  if (machine_frame)
    *machine_frame = FALSE;
  ULONG64 base = 0;
  PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(c->Rip, &base, nullptr);
  dc->ControlPc = c->Rip;
  dc->ImageBase = base;
  dc->FunctionEntry = f;
  dc->LanguageHandler = nullptr;
  dc->HandlerData = nullptr;
  if (!f) {
    if (!unwind_stack_ok(c->Rsp, 8, low, high)) {
      *ok = FALSE;
      return nullptr;
    }
    ULONG64 next_rip = *(ULONG64 *)c->Rsp;
    if (!next_rip || next_rip == c->Rip || !is_canonical_addr(next_rip) ||
        !SEH_CODE_ADDRESS(next_rip)) {
      *ok = FALSE;
      return nullptr;
    }
    dc->EstablisherFrame = c->Rsp;
    c->Rip = next_rip;
    c->Rsp += 8;
    *ok = TRUE;
    return nullptr;
  }
  PVOID data = nullptr;
  PEXCEPTION_ROUTINE handler = nullptr;
  *ok = virtual_unwind_checked(type, base, c->Rip, f, c, &data,
                               &dc->EstablisherFrame, nullptr, low, high,
                               &handler, machine_frame);
  dc->LanguageHandler = handler;
  dc->HandlerData = data;
  return handler;
}

/* ------------------------------------------------------------ dispatch */

EXCEPTION_DISPOSITION NTAPI RtlpUnwindHandler(PEXCEPTION_RECORD record,
                                              PVOID frame, PCONTEXT context,
                                              PDISPATCHER_CONTEXT dispatcher);

EXCEPTION_DISPOSITION NTAPI RtlpExceptionHandler(PEXCEPTION_RECORD record,
                                                 PVOID frame, PCONTEXT context,
                                                 PDISPATCHER_CONTEXT dc)
{
  (void)context;
  if (!record || !frame || !dc || (record->ExceptionFlags & EXCEPTION_UNWIND))
    return ExceptionContinueSearch;
  ULONG64 slot = (ULONG64)frame + 0x20;
  if (!unwind_mem_ok(slot, sizeof(PDISPATCHER_CONTEXT)))
    return ExceptionContinueSearch;
  PDISPATCHER_CONTEXT outer = *(PDISPATCHER_CONTEXT *)slot;
  if (!outer || !unwind_mem_ok((ULONG64)outer, sizeof(DISPATCHER_CONTEXT)))
    return ExceptionContinueSearch;
  if (!outer->ContextRecord ||
      !unwind_mem_ok((ULONG64)outer->ContextRecord, sizeof(CONTEXT))) {
    return ExceptionContinueSearch;
  }
  dc->EstablisherFrame = outer->EstablisherFrame;
  return ExceptionNestedException;
}

[[gnu::noinline]] static void raise_dispatch_error(NTSTATUS code,
                                                   PEXCEPTION_RECORD inner)
{
  EXCEPTION_RECORD err = {};
  err.ExceptionCode = code;
  err.ExceptionFlags = EXCEPTION_NONCONTINUABLE;
  err.ExceptionRecord = inner;
  RtlRaiseException(&err);
}

static BOOLEAN check_frame_progress(ULONG64 prev_rsp, ULONG64 prev_rip,
                                    ULONG64 next_rsp, ULONG64 next_rip,
                                    BOOLEAN machine_frame, PULONG64 low,
                                    PULONG64 high)
{
  if (next_rsp >= *low && next_rsp < *high)
    return next_rsp > prev_rsp;
  if (!machine_frame)
    return next_rsp == *high && next_rsp > prev_rsp;
  if (next_rsp == prev_rsp && next_rip == prev_rip)
    return FALSE;
  return stack_bounds_for(next_rsp, low, high);
}

SEH_EXPORT BOOLEAN NTAPI RtlDispatchFrameException(PEXCEPTION_RECORD record,
                                                   PCONTEXT context)
{
  ULONG64 low = 0, high = 0;
  if (!stack_bounds_for(context->Rsp, &low, &high)) {
    record->ExceptionFlags |= EXCEPTION_STACK_INVALID;
    return FALSE;
  }
  CONTEXT c = *context;
  DISPATCHER_CONTEXT dc;
  memset(&dc, 0, sizeof(dc));
  ULONG64 nested_frame = 0;
  for (ULONG depth = 0; depth < 4096; depth++) {
    if ((depth && !c.Rip) || !frame_in_stack_bounds(c.Rsp, low, high))
      break;
    ULONG64 prev_rsp = c.Rsp;
    ULONG64 prev_rip = c.Rip;
    ULONG64 frame_low = low, frame_high = high;
    BOOLEAN ok = FALSE, machine_frame = FALSE;
    PEXCEPTION_ROUTINE handler = unwind_frame(
        UNW_FLAG_EHANDLER, &c, &dc, low, high, &ok, &machine_frame);
    if (!ok || !check_frame_progress(prev_rsp, prev_rip, c.Rsp, c.Rip,
                                     machine_frame, &low, &high)) {
      record->ExceptionFlags |= EXCEPTION_STACK_INVALID;
      break;
    }
    if (!handler)
      continue;
    if (!frame_in_stack_bounds(dc.EstablisherFrame, frame_low, frame_high)) {
      record->ExceptionFlags |= EXCEPTION_STACK_INVALID;
      break;
    }
    ULONG64 establisher = dc.EstablisherFrame;
    dc.ContextRecord = &c;
    dc.TargetIp = 0;
    dc.ScopeIndex = 0;
    dc.HistoryTable = nullptr;
    EXCEPTION_DISPOSITION r = RtlpExecuteHandlerForException(
        record, (PVOID)establisher, context, &dc, handler);
    if (nested_frame == establisher) {
      record->ExceptionFlags &= ~EXCEPTION_NESTED_CALL;
      nested_frame = 0;
    }
    switch (r) {
    case ExceptionContinueExecution:
      if (record->ExceptionFlags & EXCEPTION_NONCONTINUABLE)
        raise_dispatch_error(STATUS_NONCONTINUABLE_EXCEPTION, record);
      return TRUE;
    case ExceptionContinueSearch:
      break;
    case ExceptionNestedException:
      record->ExceptionFlags |= EXCEPTION_NESTED_CALL;
      if (dc.EstablisherFrame > nested_frame)
        nested_frame = dc.EstablisherFrame;
      break;
    case ExceptionCollidedUnwind:
      if (handler != RtlpUnwindHandler) {
        raise_dispatch_error(STATUS_INVALID_DISPOSITION, record);
        break;
      }
      if (!stack_bounds_for(c.Rsp, &low, &high)) {
        record->ExceptionFlags |= EXCEPTION_STACK_INVALID;
        return FALSE;
      }
      break;
    default:
      raise_dispatch_error(STATUS_INVALID_DISPOSITION, record);
      break;
    }
  }
  return FALSE;
}

/* ------------------------------------------------------------ unwinding */

EXCEPTION_DISPOSITION NTAPI RtlpExecuteHandlerForUnwind(
    PEXCEPTION_RECORD record, PVOID frame, PCONTEXT context,
    PDISPATCHER_CONTEXT dispatcher, PEXCEPTION_ROUTINE handler);

EXCEPTION_DISPOSITION NTAPI RtlpUnwindHandler(PEXCEPTION_RECORD record,
                                              PVOID frame, PCONTEXT context,
                                              PDISPATCHER_CONTEXT dispatcher)
{
  (void)record;
  (void)context;
  if (!frame || !dispatcher || !dispatcher->ContextRecord)
    return ExceptionContinueSearch;
  ULONG64 slot = (ULONG64)frame + 0x20;
  if (!unwind_mem_ok(slot, sizeof(PDISPATCHER_CONTEXT)))
    return ExceptionContinueSearch;
  PDISPATCHER_CONTEXT outer = *(PDISPATCHER_CONTEXT *)slot;
  if (!outer || !unwind_mem_ok((ULONG64)outer, sizeof(DISPATCHER_CONTEXT)))
    return ExceptionContinueSearch;
  if (!outer->ContextRecord ||
      !unwind_mem_ok((ULONG64)outer->ContextRecord, sizeof(CONTEXT))) {
    return ExceptionContinueSearch;
  }
  if (!unwind_mem_ok((ULONG64)dispatcher->ContextRecord, sizeof(CONTEXT)))
    return ExceptionContinueSearch;
  *dispatcher->ContextRecord = *outer->ContextRecord;
  dispatcher->ScopeIndex = outer->ScopeIndex;
  return ExceptionCollidedUnwind;
}

static void unwind_ex_run(PVOID target_frame, PVOID target_ip,
                          PEXCEPTION_RECORD record, PVOID value, PCONTEXT cur,
                          PVOID history)
{
  RtlCaptureContext(cur);
  ULONG64 low = 0, high = 0;
  if (!stack_bounds_for(cur->Rsp, &low, &high))
    RtlRaiseStatus(STATUS_INVALID_UNWIND_TARGET);

  DISPATCHER_CONTEXT dc;
  memset(&dc, 0, sizeof(dc));
  BOOLEAN ok = FALSE, machine_frame = FALSE;
  unwind_frame(UNW_FLAG_NHANDLER, cur, &dc, low, high, &ok, &machine_frame);
  if (!ok)
    RtlRaiseStatus(STATUS_INVALID_UNWIND_TARGET);

  ULONG carried_scope = 0;
  CONTEXT next;
  for (ULONG depth = 0; depth < 4096; depth++) {
    ULONG64 prev_rsp = cur->Rsp;
    ULONG64 prev_rip = cur->Rip;
    ULONG64 frame_low = low, frame_high = high;
    ULONG64 next_low = low, next_high = high;
    next = *cur;
    PEXCEPTION_ROUTINE handler = unwind_frame(
        UNW_FLAG_UHANDLER, &next, &dc, low, high, &ok, &machine_frame);
    ULONG64 target_addr = (ULONG64)target_frame;
    BOOLEAN target_in_stack =
        target_frame && target_addr >= frame_low && target_addr < frame_high;
    if (!ok || !frame_in_stack_bounds(dc.EstablisherFrame, frame_low,
                                      frame_high) ||
        !check_frame_progress(prev_rsp, prev_rip, next.Rsp, next.Rip,
                              machine_frame, &next_low, &next_high) ||
        (target_in_stack && dc.EstablisherFrame > target_addr)) {
      RtlRaiseStatus(STATUS_INVALID_UNWIND_TARGET);
    }
    BOOLEAN target =
        target_frame && dc.EstablisherFrame == (ULONG64)target_frame;
    if (target)
      record->ExceptionFlags |= EXCEPTION_TARGET_UNWIND;
    if (handler) {
      dc.ContextRecord = cur;
      dc.TargetIp = (ULONG64)target_ip;
      dc.HistoryTable = history;
      dc.ScopeIndex = carried_scope;
      carried_scope = 0;
      EXCEPTION_DISPOSITION r = RtlpExecuteHandlerForUnwind(
          record, (PVOID)dc.EstablisherFrame, cur, &dc, handler);
      record->ExceptionFlags &=
          ~(EXCEPTION_COLLIDED_UNWIND | EXCEPTION_TARGET_UNWIND);
      if (r == ExceptionCollidedUnwind) {
        if (!stack_bounds_for(cur->Rsp, &low, &high))
          RtlRaiseStatus(STATUS_INVALID_UNWIND_TARGET);
        if (low == frame_low && high == frame_high && cur->Rsp <= prev_rsp)
          RtlRaiseStatus(STATUS_INVALID_UNWIND_TARGET);
        record->ExceptionFlags |= EXCEPTION_COLLIDED_UNWIND;
        carried_scope = dc.ScopeIndex;
        continue;
      }
      else if (r != ExceptionContinueSearch) {
        RtlRaiseStatus(STATUS_INVALID_DISPOSITION);
      }
    }
    carried_scope = 0;
    if (target)
      break;
    *cur = next;
    low = next_low;
    high = next_high;
    if (!target_frame && (!cur->Rip || !frame_in_stack_bounds(cur->Rsp, low,
                                                              high))) {
      break;
    }
  }
  cur->Rax = (ULONG64)value;
  cur->Rip = (ULONG64)target_ip;
  RtlRestoreContext(cur, record);
}

[[gnu::noinline]] static void unwind_ex_alloc(PVOID target_frame,
                                              PVOID target_ip,
                                              PEXCEPTION_RECORD record,
                                              PVOID value, PVOID history)
{
  CONTEXT scratch;
  unwind_ex_run(target_frame, target_ip, record, value, &scratch, history);
}

SEH_EXPORT void NTAPI RtlUnwindEx(PVOID target_frame, PVOID target_ip,
                                  PEXCEPTION_RECORD record, PVOID value,
                                  PCONTEXT original, PVOID history)
{
  EXCEPTION_RECORD local;
  if (!record) {
    memset(&local, 0, sizeof(local));
    local.ExceptionCode = STATUS_UNWIND;
    local.ExceptionAddress = __builtin_return_address(0);
    record = &local;
  }
  record->ExceptionFlags |= EXCEPTION_UNWINDING;
  if (!target_frame)
    record->ExceptionFlags |= EXCEPTION_EXIT_UNWIND;

  if (original)
    unwind_ex_run(target_frame, target_ip, record, value, original, history);
  else
    unwind_ex_alloc(target_frame, target_ip, record, value, history);
}

/* ------------------------------------------------------------ c language handler */

typedef struct _SCOPE_TABLE {
    ULONG Count;
    struct {
        ULONG BeginAddress;
        ULONG EndAddress;
        ULONG HandlerAddress;
        ULONG JumpTarget;
    } ScopeRecord[1];
} SCOPE_TABLE;

typedef LONG(NTAPI *PEXCEPTION_FILTER)(PEXCEPTION_POINTERS pointers, PVOID frame);
typedef void(NTAPI *PTERMINATION_HANDLER)(BOOLEAN abnormal, PVOID frame);

#define EXCEPTION_EXECUTE_HANDLER 1
#define EXCEPTION_CONTINUE_SEARCH 0

SEH_EXPORT EXCEPTION_DISPOSITION NTAPI __C_specific_handler(PEXCEPTION_RECORD record, PVOID frame, PCONTEXT context,
                                                              PDISPATCHER_CONTEXT dc)
{
    const SCOPE_TABLE *scopes = dc->HandlerData;
    if (!scopes || !unwind_mem_ok((ULONG64)scopes, sizeof(ULONG)))
      return ExceptionContinueSearch;
    ULONG count = scopes->Count;
    if (count > 0x10000u ||
        !unwind_mem_ok((ULONG64)scopes,
                       sizeof(ULONG) +
                           (ULONG64)count * sizeof(scopes->ScopeRecord[0]))) {
      return ExceptionContinueSearch;
    }
    ULONG64 pc = dc->ControlPc - dc->ImageBase;
    if (!(record->ExceptionFlags & EXCEPTION_UNWIND)) {
        for (ULONG i = dc->ScopeIndex; i < count; i++) {
            if (pc < scopes->ScopeRecord[i].BeginAddress || pc >= scopes->ScopeRecord[i].EndAddress)
                continue;
            if (!scopes->ScopeRecord[i].JumpTarget)
                continue;
            LONG filter;
            if (scopes->ScopeRecord[i].HandlerAddress == EXCEPTION_EXECUTE_HANDLER) {
                filter = EXCEPTION_EXECUTE_HANDLER;
            } else {
                EXCEPTION_POINTERS pointers = {record, context};
                filter = ((PEXCEPTION_FILTER)(dc->ImageBase + scopes->ScopeRecord[i].HandlerAddress))(&pointers, frame);
            }
            if (filter < 0)
                return ExceptionContinueExecution;
            if (filter > 0) {
                RtlUnwindEx(frame, (PVOID)(dc->ImageBase + scopes->ScopeRecord[i].JumpTarget), record,
                            (PVOID)(ULONG_PTR)(ULONG)record->ExceptionCode, dc->ContextRecord, dc->HistoryTable);
            }
        }
        return ExceptionContinueSearch;
    }
    ULONG64 target = dc->TargetIp - dc->ImageBase;
    for (ULONG i = dc->ScopeIndex; i < count; i++) {
        if (pc < scopes->ScopeRecord[i].BeginAddress || pc >= scopes->ScopeRecord[i].EndAddress)
            continue;
        if ((record->ExceptionFlags & EXCEPTION_TARGET_UNWIND) && target >= scopes->ScopeRecord[i].BeginAddress &&
            target < scopes->ScopeRecord[i].EndAddress)
            break;
        if (scopes->ScopeRecord[i].JumpTarget) {
            /* the unwind stops at an __except block of the target frame. */
            if ((record->ExceptionFlags & EXCEPTION_TARGET_UNWIND) && target == scopes->ScopeRecord[i].JumpTarget)
                break;
            continue;
        }
        dc->ScopeIndex = i + 1;
        ((PTERMINATION_HANDLER)(dc->ImageBase + scopes->ScopeRecord[i].HandlerAddress))(TRUE, frame);
    }
    return ExceptionContinueSearch;
}
