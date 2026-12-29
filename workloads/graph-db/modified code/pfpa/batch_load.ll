; ModuleID = 'batch_load.cpp'
source_filename = "batch_load.cpp"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

; Function Attrs: mustprogress nofree norecurse nosync nounwind memory(read, argmem: readwrite, inaccessiblemem: none) uwtable
define void @_Z15load_timestampsPKPKlPlm(ptr noundef readonly captures(none) %0, ptr noalias noundef writeonly captures(none) %1, i64 noundef %2) local_unnamed_addr #0 !dbg !7 {
  %4 = icmp eq i64 %2, 0, !dbg !10
  br i1 %4, label %5, label %6, !dbg !11

5:                                                ; preds = %6, %3
  ret void, !dbg !12

6:                                                ; preds = %3, %6
  %7 = phi i64 [ %12, %6 ], [ 0, %3 ]
  %8 = getelementptr inbounds nuw ptr, ptr %0, i64 %7, !dbg !13
  %9 = load ptr, ptr %8, align 8, !dbg !13, !tbaa !14
  %10 = load i64, ptr %9, align 8, !dbg !19, !tbaa !20, !vecmap.pfpa !29
  %11 = getelementptr inbounds nuw i64, ptr %1, i64 %7, !dbg !22
  store i64 %10, ptr %11, align 8, !dbg !23, !tbaa !20
  %12 = add nuw i64 %7, 1, !dbg !24
  %13 = icmp eq i64 %12, %2, !dbg !10
  br i1 %13, label %5, label %6, !dbg !11, !llvm.loop !25
}

attributes #0 = { mustprogress nofree norecurse nosync nounwind memory(read, argmem: readwrite, inaccessiblemem: none) uwtable "min-legal-vector-width"="0" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2, !3, !4, !5, !6}

!0 = distinct !DICompileUnit(language: DW_LANG_C_plus_plus_14, file: !1, isOptimized: true, runtimeVersion: 0, emissionKind: LineTablesOnly, splitDebugInlining: false, nameTableKind: None)
!1 = !DIFile(filename: "batch_load.cpp", directory: ".", checksumkind: CSK_MD5, checksum: "dd62c853b4a22feb2cc2ce392e81b0fd")
!2 = !{i32 7, !"Dwarf Version", i32 5}
!3 = !{i32 2, !"Debug Info Version", i32 3}
!4 = !{i32 1, !"wchar_size", i32 4}
!5 = !{i32 8, !"PIC Level", i32 2}
!6 = !{i32 7, !"uwtable", i32 2}
!7 = distinct !DISubprogram(name: "load_timestamps", scope: !1, file: !1, line: 3, type: !8, scopeLine: 4, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0)
!8 = !DISubroutineType(types: !9)
!9 = !{}
!10 = !DILocation(line: 5, column: 26, scope: !7)
!11 = !DILocation(line: 5, column: 5, scope: !7)
!12 = !DILocation(line: 7, column: 1, scope: !7)
!13 = !DILocation(line: 6, column: 22, scope: !7)
!14 = !{!15, !15, i64 0}
!15 = !{!"p1 long", !16, i64 0}
!16 = !{!"any pointer", !17, i64 0}
!17 = !{!"omnipotent char", !18, i64 0}
!18 = !{!"Simple C++ TBAA"}
!19 = !DILocation(line: 6, column: 21, scope: !7)
!20 = !{!21, !21, i64 0}
!21 = !{!"long", !17, i64 0}
!22 = !DILocation(line: 6, column: 9, scope: !7)
!23 = !DILocation(line: 6, column: 19, scope: !7)
!24 = !DILocation(line: 5, column: 35, scope: !7)
!25 = distinct !{!25, !11, !26, !27, !28}
!26 = !DILocation(line: 6, column: 33, scope: !7)
!27 = !{!"llvm.loop.mustprogress"}
!28 = !{!"llvm.loop.unroll.disable"}
!29 = !{!"PROFILED_V1", !"_Z15load_timestampsPKPKlPlm", !"batch_load", !"batch_load.cpp", i32 6}
