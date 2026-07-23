#pragma once

#include "duckdb/common/vector.hpp"
#include "duckdb/parser/path_pattern.hpp"
#include "duckdb/parser/tableref.hpp"
#include "duckdb/common/enums/expression_type.hpp"

namespace duckdb {

enum class OneRowPerMode : uint8_t { NONE = 0, VERTEX = 1, EDGE = 2, STEP = 3 };

class MatchExpression : public ParsedExpression {
public:
	static constexpr const ExpressionClass TYPE = ExpressionClass::BOUND_EXPRESSION;

public:
	MatchExpression() : ParsedExpression(ExpressionType::FUNCTION_REF, ExpressionClass::BOUND_EXPRESSION) {
	}

	string pg_name;
	string alias;
	vector<unique_ptr<PathPattern>> path_patterns;

	// Each element is one OPTIONAL MATCH clause (a group of path patterns that LEFT JOIN together).
	vector<vector<unique_ptr<PathPattern>>> optional_match_patterns;

	vector<unique_ptr<ParsedExpression>> column_list;

	unique_ptr<ParsedExpression> where_clause;

	// ONE ROW PER VERTEX/EDGE/STEP clause
	OneRowPerMode one_row_per = OneRowPerMode::NONE;
	vector<string> one_row_per_vars; // variable names bound in the ORP clause

	// UNION / UNION ALL branches (each is an independent MATCH block)
	vector<unique_ptr<MatchExpression>> union_matches;
	vector<bool> union_all_flags; // true = UNION ALL, false = UNION DISTINCT (parallel to union_matches)

public:
	string ToString() const override;
	bool Equals(const BaseExpression &other_p) const override;

	unique_ptr<ParsedExpression> Copy() const override;

	//! Serializes a blob into a MatchRef
	void Serialize(Serializer &serializer) const override;
	//! Deserializes a blob back into a MatchRef
	static unique_ptr<ParsedExpression> Deserialize(Deserializer &deserializer);
};

} // namespace duckdb
