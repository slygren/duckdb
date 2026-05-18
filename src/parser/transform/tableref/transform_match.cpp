#include "duckdb/parser/tableref/matchref.hpp"
#include "duckdb/parser/expression/function_expression.hpp"
#include "duckdb/parser/tableref/table_function_ref.hpp"
#include "duckdb/common/string_util.hpp"

namespace duckdb {

// Recursively serialize a PGLabelTest tree into a compact string expression.
// Leaves: lowercase label name. Ops: "|" (OR), "&" (AND), "!" (NOT).
// Sub-expressions are parenthesized when needed to preserve precedence.
static string ParseLabelExpr(const duckdb_libpgquery::PGLabelTest *lt) {
	if (!lt) {
		return "";
	}
	if (!lt->left && !lt->right) {
		return StringUtil::Lower(lt->name); // leaf
	}
	if (lt->name[0] == '!') {
		string sub = ParseLabelExpr(lt->left);
		if (sub.find_first_of("|&") != string::npos) {
			sub = "(" + sub + ")";
		}
		return "!" + sub;
	}
	// Binary: OR (|) or AND (&)
	string left_s = ParseLabelExpr(lt->left);
	string right_s = ParseLabelExpr(lt->right);
	// Parenthesize lower-precedence child in AND context
	if (lt->name[0] == '&') {
		if (left_s.find('|') != string::npos) {
			left_s = "(" + left_s + ")";
		}
		if (right_s.find('|') != string::npos) {
			right_s = "(" + right_s + ")";
		}
	}
	return left_s + lt->name[0] + right_s;
}

unique_ptr<PathElement> Transformer::TransformPathElement(duckdb_libpgquery::PGPathElement *element,
                                                          idx_t &anon_counter) {
	//! Vertex or edge pattern
	auto result = make_uniq<PathElement>(PGQPathReferenceType::PATH_ELEMENT);
	switch (element->match_type) {
	case duckdb_libpgquery::PG_MATCH_VERTEX:
		result->match_type = PGQMatchType::MATCH_VERTEX;
		break;
	case duckdb_libpgquery::PG_MATCH_EDGE_ANY:
		result->match_type = PGQMatchType::MATCH_EDGE_ANY;
		break;
	case duckdb_libpgquery::PG_MATCH_EDGE_LEFT:
		result->match_type = PGQMatchType::MATCH_EDGE_LEFT;
		break;
	case duckdb_libpgquery::PG_MATCH_EDGE_RIGHT:
		result->match_type = PGQMatchType::MATCH_EDGE_RIGHT;
		break;
	case duckdb_libpgquery::PG_MATCH_EDGE_LEFT_RIGHT:
		result->match_type = PGQMatchType::MATCH_EDGE_LEFT_RIGHT;
		break;
	default:
		throw InternalException("Unrecognized match type detected");
	}
	if (element->label_expr) {
		auto label_expression = reinterpret_cast<duckdb_libpgquery::PGLabelTest *>(element->label_expr);
		result->label = ParseLabelExpr(label_expression);
	}
	// else: result->label stays "" — anonymous (no label constraint)

	if (element->element_var) {
		result->variable_binding = element->element_var;
	} else {
		result->variable_binding = "_anon_" + to_string(anon_counter++);
	}
	return result;
}

unique_ptr<SubPath> Transformer::TransformSubPathElement(duckdb_libpgquery::PGSubPath *root,
                                                         unique_ptr<PathPattern> &path_pattern, idx_t &anon_counter) {
	auto result = make_uniq<SubPath>(PGQPathReferenceType::SUBPATH);

	result->where_clause = TransformExpression(root->where_clause);
	if (root->lower > root->upper) {
		throw ConstraintException("Lower bound greater than upper bound");
	}
	result->lower = root->lower;
	result->upper = root->upper;
	result->single_bind = root->single_bind;
	if (root->path_var) {
		result->path_variable = root->path_var;
	}
	switch (root->mode) {
	case duckdb_libpgquery::PG_PATHMODE_NONE:
		result->path_mode = PGQPathMode::NONE;
		break;
	case duckdb_libpgquery::PG_PATHMODE_WALK:
		result->path_mode = PGQPathMode::WALK;
		break;
	case duckdb_libpgquery::PG_PATHMODE_SIMPLE:
		result->path_mode = PGQPathMode::SIMPLE;
		break;
	case duckdb_libpgquery::PG_PATHMODE_TRAIL:
		result->path_mode = PGQPathMode::TRAIL;
		break;
	case duckdb_libpgquery::PG_PATHMODE_ACYCLIC:
		result->path_mode = PGQPathMode::ACYCLIC;
		break;
	}
	// ALL SHORTEST is safe even when unbounded — shortest paths are always finite.
	if (result->upper == 1 << 30 && path_pattern->all && !path_pattern->shortest &&
	    result->path_mode <= PGQPathMode::WALK) {
		throw ConstraintException("ALL unbounded with path mode WALK is not possible as this "
		                          "could lead to infinite results. Consider specifying an upper bound or"
		                          " path mode other than WALK");
	}

	//! Path sequence
	for (auto node = root->path->head; node != nullptr; node = lnext(node)) {
		// Parse path element
		auto path_node = reinterpret_cast<duckdb_libpgquery::PGNode *>(node->data.ptr_value);
		if (path_node->type == duckdb_libpgquery::T_PGPathElement) {
			auto element = reinterpret_cast<duckdb_libpgquery::PGPathElement *>(path_node);
			auto path_element = TransformPathElement(element, anon_counter);
			result->path_list.push_back(std::move(path_element));
		} else if (path_node->type == duckdb_libpgquery::T_PGSubPath) {
			auto subpath = reinterpret_cast<duckdb_libpgquery::PGSubPath *>(path_node);
			auto subpath_element = TransformSubPathElement(subpath, path_pattern, anon_counter);
			result->path_list.push_back(std::move(subpath_element));
		}
	}
	return result;
}

unique_ptr<PathPattern> Transformer::TransformPath(duckdb_libpgquery::PGPathPattern *root, idx_t &anon_counter) {
	auto result = make_uniq<PathPattern>();
	result->all = root->all;
	result->shortest = root->shortest;
	result->group = root->group;
	result->topk = root->topk;
	// ALL SHORTEST is handled in match.cpp by using allshortestpaths() + UNNEST
	if (result->topk > 1) {
		throw NotImplementedException("TopK has not been implemented yet.");
	}
	if (result->group) {
		throw NotImplementedException("GROUP has not been implemented yet.");
	}
	//! Path sequence
	for (auto node = root->path->head; node != nullptr; node = lnext(node)) {
		// Parse path element
		auto path_node = reinterpret_cast<duckdb_libpgquery::PGNode *>(node->data.ptr_value);
		if (path_node->type == duckdb_libpgquery::T_PGPathElement) {
			auto element = reinterpret_cast<duckdb_libpgquery::PGPathElement *>(path_node);
			auto path_element = TransformPathElement(element, anon_counter);
			result->path_elements.push_back(std::move(path_element));
		} else if (path_node->type == duckdb_libpgquery::T_PGSubPath) {
			auto subpath = reinterpret_cast<duckdb_libpgquery::PGSubPath *>(path_node);
			auto subpath_element = TransformSubPathElement(subpath, result, anon_counter);
			result->path_elements.push_back(std::move(subpath_element));
		} else {
			throw NotImplementedException("Path node type " + NodetypeToString(path_node->type) + " not recognized");
		}
	}

	return result;
}

unique_ptr<TableRef> Transformer::TransformMatch(duckdb_libpgquery::PGMatchClause &root) {
	auto match_info = make_uniq<MatchExpression>();
	match_info->pg_name = root.pg_name; // Name of the property graph to bind to
	string alias_name;
	if (root.graph_table) {
		alias_name = TransformQualifiedName(*root.graph_table).name;
	}
	match_info->alias = alias_name.empty() ? "" : alias_name;

	if (root.where_clause) {
		match_info->where_clause = TransformExpression(root.where_clause);
	}

	idx_t anon_counter = 0;
	for (auto node = root.paths->head; node != nullptr; node = lnext(node)) {
		auto path = reinterpret_cast<duckdb_libpgquery::PGPathPattern *>(node->data.ptr_value);
		auto transformed_path = TransformPath(path, anon_counter);
		match_info->path_patterns.push_back(std::move(transformed_path));
	}

	if (root.optional_paths) {
		for (auto opt_clause = root.optional_paths->head; opt_clause != nullptr; opt_clause = lnext(opt_clause)) {
			auto clause_paths = reinterpret_cast<duckdb_libpgquery::PGList *>(opt_clause->data.ptr_value);
			vector<unique_ptr<PathPattern>> opt_patterns;
			for (auto node = clause_paths->head; node != nullptr; node = lnext(node)) {
				auto path = reinterpret_cast<duckdb_libpgquery::PGPathPattern *>(node->data.ptr_value);
				auto transformed_path = TransformPath(path, anon_counter);
				opt_patterns.push_back(std::move(transformed_path));
			}
			match_info->optional_match_patterns.push_back(std::move(opt_patterns));
		}
	}

	TransformExpressionList(*root.columns, match_info->column_list);

	auto children = vector<unique_ptr<ParsedExpression>>();
	children.push_back(std::move(match_info));
	auto result = make_uniq<TableFunctionRef>();
	result->function = make_uniq<FunctionExpression>("duckpgq_match", std::move(children));

	return std::move(result);
}

} // namespace duckdb
