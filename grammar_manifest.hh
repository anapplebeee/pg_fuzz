/// @file
/// @brief Top-level grammar denominator derived from upstream gram.y files.
///
/// PG_STMT_PRODUCTIONS is extracted from PostgreSQL 16.4
/// src/backend/parser/gram.y (the alternatives of the `stmt:` rule, excluding
/// EMPTY). IVORY_STMT_EXTRA lists the top-level alternatives that exist in
/// IvorySQL 6.0's gram.y but not in PostgreSQL 16.4's (IvorySQL is based on a
/// newer PostgreSQL grammar; ClusterStmt is removed there and RepackStmt /
/// WaitStmt are added).
///
/// This list is a statement-level denominator only. It does not claim
/// sub-production / clause / expression coverage.

#ifndef GRAMMAR_MANIFEST_HH
#define GRAMMAR_MANIFEST_HH

static const char *PG_STMT_PRODUCTIONS[] = {
  "AlterEventTrigStmt", "AlterCollationStmt", "AlterDatabaseStmt",
  "AlterDatabaseSetStmt", "AlterDefaultPrivilegesStmt", "AlterDomainStmt",
  "AlterEnumStmt", "AlterExtensionStmt", "AlterExtensionContentsStmt",
  "AlterFdwStmt", "AlterForeignServerStmt", "AlterFunctionStmt",
  "AlterGroupStmt", "AlterObjectDependsStmt", "AlterObjectSchemaStmt",
  "AlterOwnerStmt", "AlterOperatorStmt", "AlterTypeStmt", "AlterPolicyStmt",
  "AlterSeqStmt", "AlterSystemStmt", "AlterTableStmt", "AlterTblSpcStmt",
  "AlterCompositeTypeStmt", "AlterPublicationStmt", "AlterRoleSetStmt",
  "AlterRoleStmt", "AlterSubscriptionStmt", "AlterStatsStmt",
  "AlterTSConfigurationStmt", "AlterTSDictionaryStmt", "AlterUserMappingStmt",
  "AnalyzeStmt", "CallStmt", "CheckPointStmt", "ClosePortalStmt",
  "ClusterStmt", "CommentStmt", "ConstraintsSetStmt", "CopyStmt",
  "CreateAmStmt", "CreateAsStmt", "CreateAssertionStmt", "CreateCastStmt",
  "CreateConversionStmt", "CreateDomainStmt", "CreateExtensionStmt",
  "CreateFdwStmt", "CreateForeignServerStmt", "CreateForeignTableStmt",
  "CreateFunctionStmt", "CreateGroupStmt", "CreateMatViewStmt",
  "CreateOpClassStmt", "CreateOpFamilyStmt", "CreatePublicationStmt",
  "AlterOpFamilyStmt", "CreatePolicyStmt", "CreatePLangStmt",
  "CreateSchemaStmt", "CreateSeqStmt", "CreateStmt",
  "CreateSubscriptionStmt", "CreateStatsStmt", "CreateTableSpaceStmt",
  "CreateTransformStmt", "CreateTrigStmt", "CreateEventTrigStmt",
  "CreateRoleStmt", "CreateUserStmt", "CreateUserMappingStmt",
  "CreatedbStmt", "DeallocateStmt", "DeclareCursorStmt", "DefineStmt",
  "DeleteStmt", "DiscardStmt", "DoStmt", "DropCastStmt", "DropOpClassStmt",
  "DropOpFamilyStmt", "DropOwnedStmt", "DropStmt", "DropSubscriptionStmt",
  "DropTableSpaceStmt", "DropTransformStmt", "DropRoleStmt",
  "DropUserMappingStmt", "DropdbStmt", "ExecuteStmt", "ExplainStmt",
  "FetchStmt", "GrantStmt", "GrantRoleStmt", "ImportForeignSchemaStmt",
  "IndexStmt", "InsertStmt", "ListenStmt", "RefreshMatViewStmt", "LoadStmt",
  "LockStmt", "MergeStmt", "NotifyStmt", "PrepareStmt", "ReassignOwnedStmt",
  "ReindexStmt", "RemoveAggrStmt", "RemoveFuncStmt", "RemoveOperStmt",
  "RenameStmt", "RevokeStmt", "RevokeRoleStmt", "RuleStmt", "SecLabelStmt",
  "SelectStmt", "TransactionStmt", "TruncateStmt", "UnlistenStmt",
  "UpdateStmt", "VacuumStmt", "VariableResetStmt", "VariableSetStmt",
  "VariableShowStmt", "ViewStmt"
};

static const char *IVORY_STMT_EXTRA[] = { "RepackStmt", "WaitStmt" };

/* Oracle-mode grammar extras from IvorySQL 6.0's
 * src/backend/oracle_parser/ora_gram.y (the `stmt:` rule).  The Oracle grammar
 * additionally allows TransactionStmtLegacy at the top level, which maps to
 * the same TransactionStmt node family and is not a separate stmt alternative. */
static const char *ORACLE_STMT_EXTRA[] = {
  "CreatePackageStmt", "CreatePackageBodyStmt", "CreateTypeBodyStmt",
  "AlterPackageStmt"
};

#endif